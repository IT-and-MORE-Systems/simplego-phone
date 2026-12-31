/**
 * SimpleGo - cut_env.c
 * Power cut test: disk, stdio, heap, records, random numbers and a
 * see-through cipher (cut_env.h): a tag, and one byte that follows from
 * the nonce over all of the text. So a file that is half of one write and
 * half of another does not open, and a text that should be gone can still
 * be looked for on the card.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#define CUT_HARNESS
#include "cut_port.h"
#include "cut_env.h"
#include <errno.h>
#include <stdarg.h>
#include <windows.h>

#include "ff.h"
#include "diskio.h"
#include "sodium.h"
#include "esp_err.h"
#include "smp_storage.h"
#include "sg_profile_keys.h"
#include "sg_rec_form.h"
#include "core_platform.h"
#include "nvs.h"
#include "sg_crypto.h"

cut_env_t *HE;

/* ---- writes, cuts, errors ---- */

void env_cut(void)
{
    if (!HE->armed) { printf("cut without a plan\n"); exit(3); }
    HE->armed = false;
    __builtin_longjmp(HE->jb, 1);
}

/* ---- the other task (Phone 38b) ---- */

static void second_now(void)
{
    void (*f)(void) = HE->second;
    HE->second = NULL;
    HE->pending = false;
    HE->in_second = true;
    f();
    HE->in_second = false;
}
void env_point(void)
{
    if (!HE->second || HE->in_second) return;
    if (HE->pt++ == HE->pt_at) HE->pending = true;
    if (HE->pending && HE->depth == 0) second_now();
}
static void lock_point(void)
{
    if (HE->pending && HE->depth == 0 && HE->second && !HE->in_second) second_now();
    if (!HE->moved) return;         /* the same as at the last point */
    HE->moved = false;
    env_point();
}
void env_take(void) { lock_point(); HE->depth++; }
void env_give(void) { HE->depth--; lock_point(); }

bool env_step(cut_step_t kind, bool *half)
{
    env_point();
    HE->moved = true;
    *half = false;
    long k = HE->steps++;
    if (kind == STEP_SECTOR) HE->n_sector++;
    else if (kind == STEP_RECORD) HE->n_record++;
    else HE->n_net++;
    if (HE->mode == CUT_NONE || HE->mode == CUT_ERR_SAME) return true;   /* the disk refuses */
    if (HE->mode == CUT_ERR_ONE) return k != HE->at || kind == STEP_NET;
    if (HE->mode == CUT_ERR_ALL) return k < HE->at || kind == STEP_NET;
    if (HE->mode == CUT_ERR_CARD) return k < HE->at || kind != STEP_SECTOR;
    if (k == HE->at) *half = true;      /* the caller writes what the mode says, then env_cut() */
    return true;
}

/* ---- the disk ---- */

#define SECS 9000000u               /* 4.3 GB: FAT32 with clusters of 64 KB, as the lab card */
#define PG_SECS 128u

static uint8_t *sec(uint32_t s, bool make)
{
    uint8_t **p = &HE->pg[s / PG_SECS];
    if (!*p) {
        if (!make) return NULL;
        *p = calloc(PG_SECS, 512);
    }
    return *p + (s % PG_SECS) * 512;
}

PARTITION VolToPart[FF_VOLUMES] = { { 0, 0 }, { 1, 0 } };
DSTATUS ff_disk_status(BYTE d) { (void)d; return HE->lost && !HE->fresh ? STA_NOINIT : 0; }
DSTATUS ff_disk_initialize(BYTE d)
{
    (void)d;
    if (!HE->lost || HE->fresh) return 0;
    if (!HE->may_init || HE->no_card || HE->card_gone) return STA_NOINIT;
    HE->fresh = true;
    return 0;
}
/* a transfer without a card: the device notices */
static DRESULT no_answer(void)
{
    if (HE->tells) HE->lost = true;
    return RES_ERROR;
}
static bool is_bad(uint32_t s)
{
    for (int i = 0; i < 4; i++) if (HE->bad_sec[i] && HE->bad_sec[i] == s) return true;
    return false;
}
DRESULT ff_disk_read(BYTE d, BYTE *b, DWORD s, UINT n)
{
    HE->card_reads += n;
    (void)d;
    if (HE->no_card || HE->card_gone) return no_answer();
    if (HE->lost && !HE->fresh) return RES_NOTRDY;
    for (UINT i = 0; i < n; i++) {
        if (is_bad(s + i)) return RES_ERROR;
        const uint8_t *q = sec(s + i, false);
        if (q) memcpy(b + 512 * i, q, 512);
        else memset(b + 512 * i, 0, 512);
    }
    return RES_OK;
}
DRESULT ff_disk_write(BYTE d, const BYTE *b, DWORD s, UINT n)
{
    (void)d;
    if (HE->no_card || HE->card_gone) return no_answer();
    if (HE->lost && !HE->fresh) return RES_NOTRDY;
    for (UINT i = 0; i < n; i++) if (is_bad(s + i)) return RES_ERROR;
    for (UINT i = 0; i < n; i++) {
        bool here;
        if (!env_step(STEP_SECTOR, &here)) {
            if (!HE->tells || HE->mode != CUT_ERR_CARD) return RES_ERROR;
            HE->card_gone = true;           /* pulled at this write */
            return no_answer();
        }
        if (HE->mode == CUT_ERR_SAME && HE->steps - 1 == HE->at) HE->refused = s + i;
        if (HE->refused && HE->refused == s + i) return RES_ERROR;
        uint8_t *q = sec(s + i, true);
        if (HE->rec) {
            if (HE->nundo == HE->cundo) HE->undo = realloc(HE->undo, (HE->cundo = HE->cundo ? HE->cundo * 2 : 1024) * sizeof(*HE->undo));
            HE->undo[HE->nundo].s = s + i;
            memcpy(HE->undo[HE->nundo++].old, q, 512);
        }
        memcpy(q, b + 512 * i, here && HE->mode == CUT_HALF ? 256 : 512);
        if (here) env_cut();
    }
    return RES_OK;
}
DRESULT ff_disk_ioctl(BYTE d, BYTE c, void *p)
{
    (void)d;
    if (c == GET_SECTOR_COUNT) *(LBA_t *)p = SECS;
    if (c == GET_SECTOR_SIZE) *(WORD *)p = 512;
    if (c == GET_BLOCK_SIZE) *(DWORD *)p = 1;
    return RES_OK;
}
DWORD get_fattime(void) { return ((DWORD)46 << 25) | ((DWORD)12 << 21) | ((DWORD)26 << 16); }
int ff_mutex_create(int v) { (void)v; return 1; }
void ff_mutex_delete(int v) { (void)v; }
int ff_mutex_take(int v) { (void)v; return 1; }
void ff_mutex_give(int v) { (void)v; }

/* ---- the heap of the device: gone at a restart ---- */

typedef struct blk { struct blk *next, *prev; size_t n; size_t pad; } blk_t;
static blk_t *s_blk;        /* a static: put back at a restart after env_boot freed the list */

void *cut_malloc(size_t n)
{
    blk_t *b = malloc(sizeof(*b) + n);
    if (!b) return NULL;
    b->n = n;
    b->prev = NULL;
    b->next = s_blk;
    if (s_blk) s_blk->prev = b;
    s_blk = b;
    return b + 1;
}
void *cut_calloc(size_t k, size_t n)
{
    void *p = cut_malloc(k * n);
    if (p) memset(p, 0, k * n);
    return p;
}
void cut_free(void *p)
{
    if (!p) return;
    blk_t *b = (blk_t *)p - 1;
    if (b->prev) b->prev->next = b->next;
    else s_blk = b->next;
    if (b->next) b->next->prev = b->prev;
    free(b);
}
void *cut_realloc(void *p, size_t n)
{
    if (!p) return cut_malloc(n);
    size_t o = ((blk_t *)p - 1)->n;
    void *q = cut_malloc(n);
    if (!q) return NULL;
    memcpy(q, p, o < n ? o : n);
    cut_free(p);
    return q;
}
/* ---- queues ---- */

typedef struct { unsigned n, size, have; uint8_t b[]; } cut_queue_t;
void *xQueueCreate(unsigned n, unsigned size)
{
    cut_queue_t *q = cut_calloc(1, sizeof(*q) + (size_t)n * size);
    q->n = n;
    q->size = size;
    return q;
}
void vQueueDelete(void *q) { cut_free(q); }
int xQueueSend(void *h, const void *item, uint32_t wait)
{
    cut_queue_t *q = h;
    (void)wait;
    if (q->have == q->n) return 0;
    memcpy(q->b + (size_t)q->have++ * q->size, item, q->size);
    return 1;
}
int xQueueReceive(void *h, void *item, uint32_t wait)
{
    cut_queue_t *q = h;
    (void)wait;
    if (!q->have) return 0;
    memcpy(item, q->b, q->size);
    memmove(q->b, q->b + q->size, (size_t)--q->have * q->size);
    return 1;
}

static void heap_drop(void)
{
    while (s_blk) {
        blk_t *n = s_blk->next;
        free(s_blk);
        s_blk = n;
    }
}

/* ---- every static variable of the program ---- */

static struct { uint8_t *at, *copy; size_t n; } s_sect[4];      /* constant after env_statics_keep */
static int s_nsect;
extern IMAGE_DOS_HEADER __ImageBase;

void env_statics_keep(void)
{
    uint8_t *base = (uint8_t *)&__ImageBase;
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + __ImageBase.e_lfanew);
    IMAGE_SECTION_HEADER *s = IMAGE_FIRST_SECTION(nt);
    s_nsect = 0;
    for (int i = 0; i < nt->FileHeader.NumberOfSections; i++, s++) {
        if (memcmp(s->Name, ".data", 6) != 0 && memcmp(s->Name, ".bss", 5) != 0) continue;
        s_sect[s_nsect].at = base + s->VirtualAddress;
        s_sect[s_nsect].n = s->Misc.VirtualSize;
        s_sect[s_nsect].copy = malloc(s->Misc.VirtualSize);
        s_nsect++;
    }
    for (int i = 0; i < s_nsect; i++) memcpy(s_sect[i].copy, s_sect[i].at, s_sect[i].n);
}

static void statics_back(void)
{
    /* the table itself is one of the statics: work on a copy */
    struct { uint8_t *at, *copy; size_t n; } t[4];
    int n = s_nsect;
    memcpy(t, s_sect, sizeof(t));
    for (int i = 0; i < n; i++) memcpy(t[i].at, t[i].copy, t[i].n);
}

/* ---- the card ---- */

static FATFS *fs(void) { static FATFS f; return &f; }

void env_boot(void)
{
    heap_drop();
    statics_back();
    HE->second = NULL;
    HE->depth = 0;
    HE->pending = HE->in_second = false;
    HE->booted = HE->now - 5;
    HE->starts++;
    memset(fs(), 0, sizeof(FATFS));
    HE->mounted = HE->fresh = HE->may_init = false;
    HE->lost = HE->tells && (HE->no_card || HE->card_gone);
    if (HE->no_card || HE->card_gone) { HE->no_card = true; HE->card_gone = false; return; }
    FRESULT r = f_mount(fs(), "", 1);
    if (r != FR_OK) { printf("mount: %d\n", r); exit(3); }
    HE->mounted = true;
}

void env_format(void)
{
    if (HE->pg2) {                  /* the other card is new, too */
        for (uint32_t i = 0; i <= SECS / PG_SECS; i++) free(HE->pg2[i]);
        free(HE->pg2);
        HE->pg2 = NULL;
    }
    HE->mode = CUT_NONE;
    HE->rec = false;
    HE->nundo = 0;
    for (uint32_t i = 0; i <= SECS / PG_SECS; i++) {
        if (HE->pg[i]) memset(HE->pg[i], 0, PG_SECS * 512);
    }
    memset(HE->kv, 0, sizeof(HE->kv));
    HE->va_n = 0;
    static uint8_t wk[65536];
    MKFS_PARM o = { FM_FAT32 | FM_SFD, 0, 0, 0, 65536 };
    if (f_mkfs("", &o, wk, sizeof(wk)) != FR_OK) { printf("mkfs\n"); exit(3); }
    env_boot();
    f_mkdir("/simplego");
    f_mkdir("/simplego/data");
}

void env_other_card(void)
{
    bool made = HE->pg2 != NULL;
    if (!made) HE->pg2 = calloc(SECS / PG_SECS + 1, sizeof(uint8_t *));
    uint8_t **pg = HE->pg;
    HE->pg = HE->pg2;
    HE->pg2 = pg;
    if (made) return;
    /* formatted elsewhere, behind the device's back */
    bool lost = HE->lost, gone = HE->card_gone, none = HE->no_card;
    HE->lost = HE->card_gone = HE->no_card = false;
    static FATFS f;
    static uint8_t wk[65536];
    MKFS_PARM o = { FM_FAT32 | FM_SFD, 0, 0, 0, 65536 };
    FIL x;
    UINT n = 0;
    if (f_mkfs("", &o, wk, sizeof(wk)) != FR_OK || f_mount(&f, "", 1) != FR_OK || f_mkdir("/simplego") != FR_OK ||
        f_mkdir("/simplego/data") != FR_OK || f_open(&x, "/simplego/data/somebody.dat", FA_CREATE_ALWAYS | FA_WRITE) != FR_OK ||
        f_write(&x, "somebody else's", 15, &n) != FR_OK || f_close(&x) != FR_OK) { printf("the other card\n"); exit(3); }
    /* as it was: the device's volume, not valid any more */
    memset(fs(), 0, sizeof(FATFS));
    HE->mounted = false;
    f_mount(NULL, "", 0);
    HE->lost = lost; HE->card_gone = gone; HE->no_card = none;
}

void env_base(void)
{
    memcpy(HE->kv0, HE->kv, sizeof(HE->kv));
    HE->va_mark = HE->va_n;
    HE->nundo = 0;
    HE->rec = true;
}

void env_rollback(void)
{
    while (HE->nundo) {
        HE->nundo--;
        memcpy(sec(HE->undo[HE->nundo].s, true), HE->undo[HE->nundo].old, 512);
    }
    memcpy(HE->kv, HE->kv0, sizeof(HE->kv));
    HE->va_n = HE->va_mark;
}

/* ---- stdio ---- */

#define WBUF 512                    /* picolibc's BUFSIZ */
struct cut_file { FIL f; uint8_t w[WBUF]; size_t wn; bool err; };

static const char *P(const char *p) { return strncmp(p, "/sdcard", 7) == 0 ? p + 7 : p; }

/* errno as ESP-IDF's vfs_fat sets it */
static bool fr_ok(FRESULT r)
{
    if (r == FR_OK) return true;
    errno = r == FR_NO_FILE || r == FR_NO_PATH ? ENOENT : r == FR_EXIST ? EEXIST : r == FR_NOT_READY ? ENODEV : EIO;
    return false;
}

cut_file_t *cut_fopen(const char *p, const char *m)
{
    cut_file_t *f = cut_calloc(1, sizeof(*f));
    BYTE mode = strcmp(m, "rb") == 0 ? FA_READ : strcmp(m, "r+b") == 0 ? FA_READ | FA_WRITE : FA_CREATE_ALWAYS | FA_WRITE;
    if (!fr_ok(HE->no_card ? FR_NO_PATH : f_open(&f->f, P(p), mode))) { cut_free(f); return NULL; }
    return f;
}
static int put(cut_file_t *f, const void *b, size_t n)
{
    UINT g = 0;
    if (n && (f_write(&f->f, b, (UINT)n, &g) != FR_OK || g != n)) { f->err = true; return -1; }
    return 0;
}
int cut_fflush(cut_file_t *f)
{
    size_t n = f->wn;
    f->wn = 0;
    return put(f, f->w, n);
}
size_t cut_fwrite(const void *b, size_t s, size_t n, cut_file_t *f)
{
    const uint8_t *p = b;
    size_t left = s * n;
    while (left) {
        if (f->wn == WBUF && cut_fflush(f) != 0) break;
        size_t k = WBUF - f->wn < left ? WBUF - f->wn : left;
        memcpy(f->w + f->wn, p, k);
        f->wn += k; p += k; left -= k;
    }
    return s ? (s * n - left) / s : 0;
}
size_t cut_fread(void *b, size_t s, size_t n, cut_file_t *f)
{
    UINT g = 0;
    if (cut_fflush(f) != 0) return 0;
    if (f_read(&f->f, b, (UINT)(s * n), &g) != FR_OK) return 0;
    return s ? g / s : 0;
}
int cut_fseek(cut_file_t *f, long o, int w)
{
    if (cut_fflush(f) != 0) return -1;
    long t = w == SEEK_END ? (long)f_size(&f->f) + o : w == SEEK_CUR ? (long)f_tell(&f->f) + o : o;
    return t >= 0 && f_lseek(&f->f, (FSIZE_t)t) == FR_OK ? 0 : -1;
}
long cut_ftell(cut_file_t *f) { return (long)f_tell(&f->f) + (long)f->wn; }
int cut_fsync(cut_file_t *f) { return f_sync(&f->f) == FR_OK ? 0 : -1; }
int cut_fclose(cut_file_t *f)
{
    int r = cut_fflush(f);
    if (f_close(&f->f) != FR_OK) r = -1;
    cut_free(f);
    return r;
}
int cut_ftruncate(cut_file_t *f, long n)
{
    /* as vfs_fat: the position moves to n */
    if (f_lseek(&f->f, (FSIZE_t)n) != FR_OK || (long)f_tell(&f->f) != n) return -1;
    return f_truncate(&f->f) == FR_OK ? 0 : -1;
}
int cut_fgetc(cut_file_t *f) { uint8_t c; return cut_fread(&c, 1, 1, f) == 1 ? c : EOF; }
int cut_fputc(int c, cut_file_t *f) { uint8_t b = (uint8_t)c; return cut_fwrite(&b, 1, 1, f) == 1 ? c : EOF; }
int cut_remove(const char *p) { return fr_ok(HE->no_card ? FR_NO_PATH : f_unlink(P(p))) ? 0 : -1; }
int cut_rename(const char *a, const char *b) { return fr_ok(HE->no_card ? FR_NO_PATH : f_rename(P(a), P(b))) ? 0 : -1; }
int cut_mkdir(const char *p) { return fr_ok(HE->no_card ? FR_NO_PATH : f_mkdir(P(p))) ? 0 : -1; }
int cut_stat(const char *p, struct stat *st)
{
    FILINFO i;
    if (!fr_ok(HE->no_card ? FR_NO_PATH : f_stat(P(p), &i))) return -1;
    memset(st, 0, sizeof(*st));
    st->st_size = (long)i.fsize;
    return 0;
}

int64_t esp_timer_get_time(void) { return (HE->now - HE->booted) * 1000000; }
int64_t env_wall(void) { return HE->unset ? 0 : HE->now + HE->wrong; }
/* without a clock the C library counts from the start */
time_t cut_time(time_t *t)
{
    time_t n = (time_t)(HE->unset ? HE->now - HE->booted : env_wall());
    if (t) *t = n;
    return n;
}

int cut_log(const char *lvl, const char *tag, const char *fmt, ...)
{
    if (!HE->verbose) return 0;
    va_list a;
    va_start(a, fmt);
    printf("    %s %s: ", lvl, tag);
    vprintf(fmt, a);
    printf("\n");
    va_end(a);
    return 0;
}

/* ---- the NVS: one write per record ---- */

static kv_t *kv(const char *k, bool make)
{
    kv_t *e = NULL;
    for (int i = 0; i < KV_MAX; i++) {
        if (HE->kv[i].v && strcmp(HE->kv[i].k, k) == 0) return &HE->kv[i];
        if (!HE->kv[i].v && !e) e = &HE->kv[i];
    }
    if (!make) return NULL;
    if (!e) { printf("no room for a record\n"); exit(3); }
    return e;
}
/* The namespaces are one table: no device key is a record's name. */
esp_err_t nvs_open(const char *ns, nvs_open_mode_t m, nvs_handle_t *h) { (void)ns; (void)m; *h = 1; return ESP_OK; }
void nvs_close(nvs_handle_t h) { (void)h; }
esp_err_t nvs_commit(nvs_handle_t h) { (void)h; return ESP_OK; }
static uint8_t *s_back;
static size_t s_back_n;
esp_err_t nvs_set_blob(nvs_handle_t h, const char *k, const void *d, size_t n)
{
    (void)h;
    if (strlen(k) > 15) return ESP_ERR_INVALID_ARG;
    if (HE->other_side) {
        /* not stored; it is read back once (smp_storage_save_blob_sync) */
        s_back = realloc(s_back, n);
        memcpy(s_back, d, n);
        s_back_n = n;
        return ESP_OK;
    }
    bool here;
    if (!env_step(STEP_RECORD, &here)) return ESP_FAIL;
    if (!here || HE->mode == CUT_WHOLE) {
        if (HE->va_n + n > HE->va_cap) { printf("record space\n"); exit(3); }
        kv_t *e = kv(k, true);
        snprintf(e->k, sizeof(e->k), "%s", k);
        e->v = HE->va + HE->va_n;
        e->n = (uint32_t)n;
        e->gone = 0;
        memcpy(e->v, d, n);
        HE->va_n += n;
    }
    if (here) env_cut();
    return ESP_OK;
}
static bool unread(const char *k)
{
    if (HE->rd == RD_GOOD || (!HE->rd_all && strcmp(HE->rd_key, k) != 0)) return false;
    HE->rd_failed++;
    if (HE->rd == RD_ONCE) HE->rd = RD_GOOD;
    return true;
}
esp_err_t nvs_get_blob(nvs_handle_t h, const char *k, void *b, size_t *n)
{
    (void)h;
    if (HE->other_side) {
        if (!b || !s_back_n || *n < s_back_n) return ESP_ERR_NVS_NOT_FOUND;
        memcpy(b, s_back, s_back_n);
        *n = s_back_n;
        s_back_n = 0;
        return ESP_OK;
    }
    if (!b) {                       /* its size is asked for first: one point for both */
        env_point();
        HE->moved = true;
    }
    kv_t *e = kv(k, false);
    if (unread(k)) return HE->rd == RD_NOMEM ? ESP_ERR_NO_MEM : 0x10b;
    if (!e) return ESP_ERR_NVS_NOT_FOUND;
    if (!b) { *n = e->n; return ESP_OK; }
    if (e->gone) {
        /* readVariableLengthItemData, then the next read finds the index
         * without its data and drops that, too */
        esp_err_t r = e->gone == 1 ? ESP_ERR_NVS_NOT_FOUND : ESP_FAIL;
        if (e->gone++ > 1) memset(e, 0, sizeof(*e));
        return r;
    }
    if (e->n > *n) return 0x110c;
    memcpy(b, e->v, e->n);
    *n = e->n;
    return ESP_OK;
}
esp_err_t nvs_erase_key(nvs_handle_t h, const char *k)
{
    (void)h;
    if (HE->other_side) return ESP_OK;
    kv_t *e = kv(k, false);
    if (!e) return ESP_ERR_NVS_NOT_FOUND;
    bool here;
    if (!env_step(STEP_RECORD, &here)) return ESP_FAIL;
    if (!here || HE->mode == CUT_WHOLE) memset(e, 0, sizeof(*e));
    if (here) env_cut();
    return ESP_OK;
}
struct cut_nvs_it { int i; };
static struct cut_nvs_it s_it;
esp_err_t nvs_entry_next(nvs_iterator_t *it)
{
    for ((*it)->i++; (*it)->i < KV_MAX; (*it)->i++) if (HE->kv[(*it)->i].v) return ESP_OK;
    *it = NULL;
    return ESP_ERR_NVS_NOT_FOUND;
}
esp_err_t nvs_entry_find(const char *p, const char *ns, nvs_type_t t, nvs_iterator_t *it)
{
    (void)p; (void)ns; (void)t;
    if (HE->rd && HE->rd_all) { *it = NULL; return ESP_ERR_NO_MEM; }
    s_it.i = -1;
    *it = &s_it;
    return nvs_entry_next(it);
}
esp_err_t nvs_entry_info(nvs_iterator_t it, nvs_entry_info_t *o)
{
    memset(o, 0, sizeof(*o));
    snprintf(o->key, sizeof(o->key), "%s", HE->kv[it->i].k);
    o->type = NVS_TYPE_BLOB;
    return ESP_OK;
}
void nvs_release_iterator(nvs_iterator_t it) { (void)it; }
esp_err_t nvs_get_stats(const char *p, nvs_stats_t *st) { (void)p; memset(st, 0, sizeof(*st)); return ESP_OK; }

void env_unread(rd_t how, const char *key, bool all)
{
    HE->rd = how;
    HE->rd_all = all;
    snprintf(HE->rd_key, sizeof(HE->rd_key), "%s", key ? key : "");
    HE->rd_failed = 0;
}
bool env_damage(const char *key)
{
    kv_t *e = kv(key, false);
    if (e) e->gone = 1;
    return e != NULL;
}
bool env_has(const char *key) { return kv(key, false) != NULL; }

/* smp_storage.c is the device's own; only the card is the test's */
int sg_platform_sd_mount(void)
{
    if (!HE->tells) return HE->no_card ? -1 : 0;
    if (!HE->lost) return 0;
    if (HE->no_card || HE->card_gone) return -1;
    HE->may_init = true;
    FF_DIR d;
    if (!HE->mounted) f_mount(fs(), "", 0);
    bool ok = f_opendir(&d, "/") == FR_OK;
    HE->may_init = HE->fresh = false;
    if (ok) HE->mounted = true;
    HE->lost = !ok;
    return ok ? 0 : -1;
}
void sg_platform_sd_unmount(void) {}
sg_sd_state_t sg_platform_sd_state(void) { return HE->tells && HE->lost ? SG_SD_NONE : SG_SD_OK; }
void sg_platform_sd_check(void) { if (HE->tells && (HE->no_card || HE->card_gone)) HE->lost = true; }
bool smp_storage_sd_available(void) { return !HE->no_card && !HE->lost; }
/* the device's (smp_storage.c), with the test's word for the card */
bool smp_storage_sd_again(void) { return sg_platform_sd_mount() == 0; }
bool sg_platform_storage_lock(uint32_t ms) { (void)ms; return true; }
void sg_platform_storage_unlock(void) {}

/* ---- random numbers, the same in every run ---- */

static uint32_t rnd32(void)
{
    uint64_t z = (HE->rng += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return (uint32_t)(z ^ (z >> 31));
}
static void rnd_buf(void *const b, const size_t n) { for (size_t i = 0; i < n; i++) ((uint8_t *)b)[i] = (uint8_t)(rnd32() >> 7); }
static const char *rnd_name(void) { return "cut"; }
static randombytes_implementation s_rnd = { .implementation_name = rnd_name, .random = rnd32, .buf = rnd_buf };
uint32_t esp_random(void) { return rnd32(); }
void esp_fill_random(void *b, size_t n) { rnd_buf(b, n); }
int sg_entropy_fill(void *b, size_t n);
int sg_entropy_fill(void *b, size_t n) { rnd_buf(b, n); return 0; }

/* ---- the see-through cipher ---- */

static void mix(uint64_t h[2], const void *p, size_t n)
{
    const uint8_t *b = p;
    h[0] ^= n * 0x9E3779B97F4A7C15ull;
    while (n) {
        uint64_t w = 0;
        size_t k = n < 8 ? n : 8;
        memcpy(&w, b, k);
        h[0] = (h[0] ^ w) * 0xff51afd7ed558ccdull;
        h[0] ^= h[0] >> 32;
        h[1] = (h[1] + h[0]) * 0xc4ceb9fe1a85ec53ull;
        h[1] ^= h[1] >> 29;
        b += k; n -= k;
    }
}
static void tag_of(const uint8_t *k, const void *iv, size_t ivn, const void *aad, size_t an, const void *pt, size_t n, uint8_t t[16])
{
    uint64_t h[2] = { 1, 2 };
    mix(h, k, 32); mix(h, iv, ivn);
    if (an) mix(h, aad, an);
    mix(h, pt, n);
    memcpy(t, h, 16);
}
/* every byte with the same other one, which follows from the nonce: what
 * is half of one write and half of another does not open, and a text can
 * still be looked for on the card (holds()) */
static void veil(const uint8_t *iv, size_t ivn, const uint8_t *in, size_t n, uint8_t *out)
{
    uint64_t h[2] = { 5, 6 };
    mix(h, iv, ivn);
    uint8_t v = (uint8_t)(h[0] ^ (h[0] >> 32));
    memmove(out, in, n);
    for (size_t i = 0; i < n; i++) out[i] ^= v;
}
int sg_aes256gcm_encrypt(const uint8_t *k, const uint8_t *iv, size_t ivn, const uint8_t *a, size_t an, const uint8_t *pt, size_t n, uint8_t *ct, uint8_t *t)
{
    uint8_t w[16];
    tag_of(k, iv, ivn, a, an, pt, n, w);
    veil(iv, ivn, pt, n, ct);
    memcpy(t, w, 16);
    return 0;
}
int sg_aes256gcm_decrypt(const uint8_t *k, const uint8_t *iv, size_t ivn, const uint8_t *a, size_t an, const uint8_t *ct, size_t n, const uint8_t *t, uint8_t *pt)
{
    uint8_t w[16], *b = malloc(n + 1);
    veil(iv, ivn, ct, n, b);
    tag_of(k, iv, ivn, a, an, b, n, w);
    int rc = memcmp(w, t, 16) == 0 ? 0 : -1;
    if (rc == 0) memcpy(pt, b, n);
    free(b);
    return rc;
}
static int kdf(const uint8_t *s, size_t sn, const uint8_t *k, size_t kn, const uint8_t *i, size_t in, uint8_t *o, size_t on)
{
    uint64_t h[2] = { 3, 4 };
    if (sn) mix(h, s, sn);
    mix(h, k, kn);
    if (in) mix(h, i, in);
    for (size_t p = 0; p < on; p += 16) {
        uint64_t c = p + 1;
        mix(h, &c, 8);
        memcpy(o + p, h, on - p < 16 ? on - p : 16);
    }
    return 0;
}
int sg_hkdf_sha256(const uint8_t *s, size_t sn, const uint8_t *k, size_t kn, const uint8_t *i, size_t in, uint8_t *o, size_t on) { return kdf(s, sn, k, kn, i, in, o, on); }
int sg_hkdf_sha512(const uint8_t *s, size_t sn, const uint8_t *k, size_t kn, const uint8_t *i, size_t in, uint8_t *o, size_t on) { return kdf(s, sn, k, kn, i, in, o, on); }
int sg_sha256(const uint8_t *in, size_t n, uint8_t *o) { return kdf(NULL, 0, in, n, NULL, 0, o, 32); }
void sg_memzero(void *p, size_t n) { memset(p, 0, n); }

/* ---- the profile's keys ---- */

bool sg_profile_is_open(void);
bool sg_profile_is_open(void) { return true; }
void sg_profile_migrate_history_files(void) {}
bool sg_profile_file_name(const char *l, char out[13])
{
    const char *dot = strrchr(l, '.');
    size_t base = dot ? (size_t)(dot - l) : strlen(l);
    uint8_t h[4];
    kdf(NULL, 0, (const uint8_t *)l, base, NULL, 0, h, 4);
    snprintf(out, 13, "%02x%02x%02x%02x.%.3s", h[0], h[1], h[2], h[3], dot ? dot + 1 : "bin");
    return true;
}
static const uint8_t s_kfile[32] = "the key of the profile's files";
/* the records keep their names here, so the test can say which one it means */
bool sg_profile_rec_name(const char *l, char out[16]) { return l && snprintf(out, 16, "%s", l) < 16; }
/* in the device's form (sg_rec_form.h), under the test's own cipher */
int sg_profile_rec_seal(const char *st, const void *pt, size_t n, uint8_t *out)
{
    char ad[32];
    size_t all = sg_rec_size(n) - SG_REC_SEAL;
    uint8_t *w = malloc(all);
    snprintf(ad, sizeof(ad), SG_REC_AD "%s", st);
    sg_rec_fill(w, pt, n);
    int rc = sg_profile_file_seal(ad, w, all, out);
    free(w);
    return rc;
}
int sg_profile_rec_open(const char *st, uint8_t *buf, size_t n, uint8_t **pt, size_t *len)
{
    char ad[32];
    snprintf(ad, sizeof(ad), SG_REC_AD "%s", st);
    if (n < SG_REC_SEAL) return -1;
    *pt = buf + SG_REC_SEAL;
    *len = n - SG_REC_SEAL;
    if (sg_rec_size_ok(n) && sg_profile_file_open(ad, buf, n, *pt) == 0) {
        *pt = sg_rec_data(*pt, *len, len);
        return *pt ? 0 : -1;
    }
    return sg_profile_file_open(st, buf, n, *pt);
}
int sg_profile_file_seal(const char *n83, const void *pt, size_t n, uint8_t *out)
{
    rnd_buf(out, 24);
    return sg_aes256gcm_encrypt(s_kfile, out, 24, (const uint8_t *)n83, strlen(n83), pt, n, out + 40, out + 24);
}
int sg_profile_file_open(const char *n83, const uint8_t *in, size_t n, void *pt)
{
    if (n < 40) return -1;
    return sg_aes256gcm_decrypt(s_kfile, in, 24, (const uint8_t *)n83, strlen(n83), in + 40, n - 40, in + 24, pt);
}
int sg_profile_store_key(uint64_t id, uint8_t k[32]) { return kdf(s_kfile, 32, (const uint8_t *)&id, 8, NULL, 0, k, 32); }

/* ---- the card, looked at from outside ---- */

static uint32_t fat(uint32_t c)
{
    uint32_t v;
    const uint8_t *q = sec((uint32_t)fs()->fatbase + c / 128, false);
    if (!q) return 0;
    memcpy(&v, q + (c % 128) * 4, 4);
    return v & 0x0FFFFFFF;
}

#define DATA "/simplego/data"

int env_list(char (*out)[13], int cap)
{
    FF_DIR d;
    FILINFO i;
    int n = 0;
    if (f_opendir(&d, DATA) != FR_OK) return 0;
    while (n < cap && f_readdir(&d, &i) == FR_OK && i.fname[0]) snprintf(out[n++], 13, "%s", i.fname);
    f_closedir(&d);
    return n;
}

long env_file_size(const char *n83)
{
    char p[40];
    FILINFO i;
    snprintf(p, sizeof(p), DATA "/%s", n83);
    return f_stat(p, &i) == FR_OK ? (long)i.fsize : -1;
}

void env_fsck(fsck_t *r)
{
    memset(r, 0, sizeof(*r));
    static struct { uint32_t c; int f; } own[4096];
    int nown = 0;
    static char names[512][13];
    int n = env_list(names, 512);
    r->files = n;
    for (int k = 0; k < n; k++) {
        char p[40];
        FIL f;
        snprintf(p, sizeof(p), DATA "/%s", names[k]);
        memset(&f, 0, sizeof(f));
        if (f_open(&f, p, FA_READ) != FR_OK) continue;
        uint32_t c = f.obj.sclust;
        int64_t left = (int64_t)f.obj.objsize;
        f_close(&f);
        while (c >= 2 && c < fs()->n_fatent) {
            int o = 0;
            while (o < nown && own[o].c != c) o++;
            if (o < nown) {
                r->shared++;
                snprintf(r->what, sizeof(r->what), "%s and %s share cluster %u", names[own[o].f], names[k], (unsigned)c);
                break;
            }
            if (nown < 4096) { own[nown].c = c; own[nown++].f = k; }
            uint32_t v = fat(c);
            left -= 65536;
            if (v == 0) {
                r->freed++;
                snprintf(r->what, sizeof(r->what), "%s lies on cluster %u, which is marked free", names[k], (unsigned)c);
                break;
            }
            if (v >= 0x0FFFFFF8) break;
            c = v;
        }
        if (left > 0 && !r->freed && !r->shared) {
            r->shorter++;
            snprintf(r->what, sizeof(r->what), "%s is longer than its clusters", names[k]);
        }
    }
    uint32_t used = 0;
    uint32_t top = 0;
    for (int o = 0; o < nown; o++) if (own[o].c > top) top = own[o].c;
    for (uint32_t c = 2; c < top + 64 && c < fs()->n_fatent; c++) used += fat(c) != 0;
    /* less the two directories and the root */
    r->lost = (int)used - nown - 3;
}

static bool holds(const uint8_t *b, size_t n, const char *m)
{
    /* as it is, or behind the veil of any nonce */
    size_t k = strlen(m);
    for (size_t i = 0; i + k <= n; i++) {
        uint8_t v = (uint8_t)(b[i] ^ (uint8_t)m[0]);
        size_t j = 1;
        while (j < k && (uint8_t)(b[i + j] ^ (uint8_t)m[j]) == v) j++;
        if (j == k) return true;
    }
    return false;
}

static uint32_t first_cluster(const char *name83)
{
    FIL f;
    char p[40];
    snprintf(p, sizeof(p), DATA "/%s", name83);
    memset(&f, 0, sizeof(f));
    if (f_open(&f, p, FA_READ) != FR_OK) { printf("no file %s\n", name83); exit(3); }
    uint32_t c = f.obj.sclust;
    f_close(&f);
    return c;
}

void env_free_chain(const char *name83)
{
    for (uint32_t c = first_cluster(name83), nx; c >= 2 && c < 0x0FFFFFF8; c = nx) {
        nx = fat(c);
        memset(sec((uint32_t)fs()->fatbase + c / 128, true) + (c % 128) * 4, 0, 4);
    }
}

void env_bad_sector(const char *name83, uint32_t off, int which)
{
    uint32_t c = first_cluster(name83), per = fs()->csize * 512u;
    for (; off >= per; off -= per) c = fat(c);
    HE->bad_sec[which] = (uint32_t)fs()->database + (c - 2) * fs()->csize + off / 512;
}

int env_scan(const char *marker, char *names, size_t cap)
{
    static char list[512][13];
    int n = env_list(list, 512), hit = 0;
    if (cap) names[0] = '\0';
    for (int k = 0; k < n; k++) {
        char p[40];
        FIL f;
        snprintf(p, sizeof(p), DATA "/%s", list[k]);
        memset(&f, 0, sizeof(f));
        if (f_open(&f, p, FA_READ) != FR_OK) continue;
        UINT g = 0, sz = (UINT)f_size(&f);
        uint8_t *b = malloc(sz + 1);
        f_read(&f, b, sz, &g);
        f_close(&f);
        if (holds(b, g, marker)) {
            hit++;
            size_t l = strlen(names);
            if (l + 15 < cap) snprintf(names + l, cap - l, "%s ", list[k]);
        }
        free(b);
    }
    return hit;
}

int env_scan_records(const char *marker)
{
    int hit = 0;
    for (int i = 0; i < KV_MAX; i++) if (HE->kv[i].v && holds(HE->kv[i].v, HE->kv[i].n, marker)) hit++;
    return hit;
}

void env_init(void)
{
    HE = calloc(1, sizeof(*HE));
    HE->pg = calloc(SECS / PG_SECS + 1, sizeof(*HE->pg));
    HE->va_cap = 64u << 20;
    HE->va = malloc(HE->va_cap);
    HE->now = 1798300000;
    randombytes_set_implementation(&s_rnd);
    if (sodium_init() < 0) exit(3);
}
