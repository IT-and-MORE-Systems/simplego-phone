/**
 * SimpleGo - sg_vault.c
 * The vault's notes (sg_vault.h)
 *
 * Index: record "vlt_idx" of the open profile, a count and the note ids.
 * Note file: logical name "note_XXXXXXXX.bin" (the id), keyed 8.3 name in
 * SG_PROFILE_DATA_DIR, content sealed under the profile's file key:
 *   version (1) | edited (int64 LE) | title length (u16 LE) | title |
 *   text length (u16 LE) | text
 * A new note's id goes into the index before its file is written, so the
 * cleanup after an erase (sg_profile.c) never takes it for a stranger's.
 *
 * Phone 38, so that a power cut leaves the old or the new text:
 *   A changed note: the whole new content goes into the helper "notes.sav"
 *   first (sealed under its own name: note id (u32 LE) | the first 32
 *   bytes of the note's file as it was | content as above), then in place
 *   into the note's file, then the helper is destroyed. While the note's
 *   file still begins as it did, or does not open, the helper counts.
 *   A deleted note: its id goes into the record "vlt_del" first, then its
 *   file, its id and its item go, then that record.
 *   A new note: id, file, item. An id without an item is looked at when the
 *   profile is opened, and a whole file gets its item. An id without a file
 *   stays: with another card in the slot every note looks like that.
 * settle() finishes what was left of the first two; it runs before anything
 * else after the profile was opened. An older firmware sees none of this
 * and leaves it alone.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "sg_vault.h"
#include "sg_cardfile.h"
#include "sg_files.h"
#include "sg_profile.h"
#include "sg_profile_keys.h"
#include "smp_storage.h"
#include "core_platform.h"
#include "sg_entropy.h"
#include "sg_stamp.h"

#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include "esp_log.h"
#include "nvs.h"
#include "sodium.h"

static const char *TAG = "SG_VAULT";

#define IDX_REC     "vlt_idx"
#define DEL_REC     "vlt_del"       /* Phone 38: the note that is being deleted (its id) */
#define SIDE_FILE   "notes.sav"     /* Phone 38: the helper for a changed note */
#define NOTE_VER    1
#define NOTE_MAX    (1 + 8 + 2 + SG_NOTE_TITLE_MAX + 2 + SG_NOTE_TEXT_MAX)
#define HEAD_LEN    32              /* a file's first bytes: its nonce, another one with every write */
#define SIDE_HEAD   (4 + HEAD_LEN)

typedef struct {
    uint16_t count;
    uint32_t id[SG_VAULT_MAX_NOTES];
} vault_idx_t;

/* nothing of an earlier change is left; the note that is being deleted */
static bool s_settled;
static uint32_t s_going;

#if CONFIG_SIMPLEGO_FILES
/* the notes' items are in the file index: one mutex for both */
static void hold(void) { sg_files_hold(); }
static void release(void) { sg_files_release(); }
static int item_put(uint32_t id, const char *title, int64_t edited) { return sg_files_note_put(id, title, edited, 0); }
static int64_t item_time(uint32_t id) { return sg_files_note_time(id); }
static int item_gone(uint32_t id) { return sg_files_note_gone(id); }
#else
static void hold(void) {}
static void release(void) {}
static int item_put(uint32_t id, const char *title, int64_t edited) { (void)id; (void)title; (void)edited; return 0; }
static int64_t item_time(uint32_t id) { (void)id; return 0; }
static int item_gone(uint32_t id) { (void)id; return 0; }
#endif

bool sg_vault_available(void)
{
    return sg_profile_is_open() && smp_storage_sd_available();
}

static bool idx_load(vault_idx_t *x)
{
    memset(x, 0, sizeof(*x));
    size_t len = 0;
    esp_err_t err = smp_storage_load_pair(IDX_REC, x, sizeof(*x), &len);
    if (err == ESP_ERR_NVS_NOT_FOUND) return true;
    if (err != ESP_OK || len < sizeof(uint16_t) || x->count > SG_VAULT_MAX_NOTES) {
        memset(x, 0, sizeof(*x));
        return err == ESP_ERR_NVS_NOT_FOUND;
    }
    return true;
}

static bool idx_save(const vault_idx_t *x)
{
    /* Phone 38: twice, and also when it is empty */
    size_t len = offsetof(vault_idx_t, id) + (size_t)x->count * sizeof(uint32_t);
    return smp_storage_save_pair(IDX_REC, x, len) == ESP_OK;
}

static bool note_path(uint32_t id, char *path, size_t cap, char n83[13])
{
    char logical[24];
    if (id) snprintf(logical, sizeof(logical), "note_%08lx.bin", (unsigned long)id);
    else snprintf(logical, sizeof(logical), SIDE_FILE);         /* no note has the id 0 */
    if (!sg_profile_file_name(logical, n83)) return false;
    snprintf(path, cap, "%s/%s", SG_PROFILE_DATA_DIR, n83);
    return true;
}

int sg_vault_own_files(char (*out)[13], int cap)
{
    vault_idx_t *x = malloc(sizeof(*x));
    if (!x) return -1;
    int n = 0;
    char path[64];
    if (n < cap && note_path(0, path, sizeof(path), out[n])) n++;
    bool known = idx_load(x);
    for (int i = 0; known && i < x->count && n < cap; i++) {
        if (note_path(x->id[i], path, sizeof(path), out[n])) n++;
    }
    free(x);
    return known ? n : -1;
}

/* A note's file (id 0: the helper) opened into a new buffer (*pt, *len:
 * wipe and free): 1, 0 not there (or never written to its end), -1 it does
 * not open, -2 the card did not answer. head (may be NULL): how the file
 * begins, zeros if it is not there. */
static int file_open(uint32_t id, uint8_t **pt, int *len, uint8_t *head)
{
    char path[64], n83[13];
    uint8_t *raw = NULL;
    size_t size = 0;
    *pt = NULL;
    *len = 0;
    if (head) memset(head, 0, HEAD_LEN);
    if (!note_path(id, path, sizeof(path), n83) || !sg_platform_storage_lock(3000)) return -2;
    int rc = sg_cardfile_get(path, 16384, &raw, &size);
    sg_platform_storage_unlock();
    if (rc < 0) return -2;
    if (rc == 0 || size == 0) {
        free(raw);
        return 0;
    }
    rc = -1;
    if (head) memcpy(head, raw, size < HEAD_LEN ? size : HEAD_LEN);
    if (size > SG_SEAL_OVERHEAD) {
        size_t n = size - SG_SEAL_OVERHEAD;
        uint8_t *b = malloc(n + 1);
        if (!b) {
            rc = -2;
        } else if (sg_profile_file_open(n83, raw, size, b) == 0) {
            b[n] = 0;
            *pt = b;
            *len = (int)n;
            rc = 1;
        } else {
            free(b);
        }
    }
    free(raw);
    return rc;
}

static void pt_free(uint8_t *pt, int len)
{
    if (!pt) return;
    sodium_memzero(pt, (size_t)len);
    free(pt);
}

/* pt sealed as the content of a note's file (id 0: the helper), in place */
static bool file_put(uint32_t id, const uint8_t *pt, size_t len)
{
    char path[64], n83[13];
    uint8_t *sealed = malloc(len + SG_SEAL_OVERHEAD);
    bool ok = false;
    if (sealed && note_path(id, path, sizeof(path), n83) && sg_profile_file_seal(n83, pt, len, sealed) == 0 &&
        sg_platform_storage_lock(3000)) {
        mkdir(SG_PROFILE_DATA_DIR, 0755);
        ok = sg_cardfile_put(path, sealed, len + SG_SEAL_OVERHEAD);
        sg_platform_storage_unlock();
    }
    free(sealed);
    return ok;
}

static bool file_destroy(uint32_t id)
{
    char path[64], n83[13];
    if (!note_path(id, path, sizeof(path), n83) || !sg_platform_storage_lock(3000)) return false;
    bool ok = sg_cardfile_destroy(path);
    sg_platform_storage_unlock();
    return ok;
}

static bool settle(void);

/* The note's content opened into a new buffer; its length or -1 */
static int note_load(uint32_t id, uint8_t **pt_out)
{
    int len = 0;
    *pt_out = NULL;
    if (!id) return -1;
    if (!settle()) {
        if (id == s_going) return -1;
        /* the card did not take the last change: it is in the helper */
        uint8_t *side = NULL;
        if (file_open(0, &side, &len, NULL) == 1 && len > SIDE_HEAD &&
            id == ((uint32_t)side[0] | ((uint32_t)side[1] << 8) | ((uint32_t)side[2] << 16) | ((uint32_t)side[3] << 24))) {
            memmove(side, side + SIDE_HEAD, (size_t)(len - SIDE_HEAD) + 1);
            *pt_out = side;
            return len - SIDE_HEAD;
        }
        pt_free(side, len);
    }
    return file_open(id, pt_out, &len, NULL) == 1 ? len : -1;
}

/* Parse a note's plaintext: pointers into pt */
static bool note_parse(const uint8_t *pt, int len, int64_t *edited, const char **title, size_t *title_len,
                       const char **text, size_t *text_len)
{
    if (len < 1 + 8 + 2 + 2 || pt[0] != NOTE_VER) return false;
    int64_t t = 0;
    for (int i = 7; i >= 0; i--) t = (t << 8) | pt[1 + i];
    size_t p = 9;
    size_t tl = (size_t)pt[p] | ((size_t)pt[p + 1] << 8);
    p += 2;
    if (p + tl + 2 > (size_t)len) return false;
    const char *ti = (const char *)&pt[p];
    p += tl;
    size_t xl = (size_t)pt[p] | ((size_t)pt[p + 1] << 8);
    p += 2;
    if (p + xl > (size_t)len) return false;
    *edited = t;
    *title = ti;
    *title_len = tl;
    *text = (const char *)&pt[p];
    *text_len = xl;
    return true;
}

static void copy_str(char *dst, size_t cap, const char *src, size_t len)
{
    if (!cap) return;
    if (len > cap - 1) {
        len = cap - 1;
        while (len > 0 && ((uint8_t)src[len] & 0xC0) == 0x80) len--;   /* whole characters */
    }
    memcpy(dst, src, len);
    dst[len] = '\0';
}

int sg_vault_read(uint32_t id, char *title, size_t title_cap, char *text, size_t text_cap, int64_t *edited)
{
    if (!sg_vault_available()) return -1;
    uint8_t *pt = NULL;
    hold();
    int len = note_load(id, &pt);
    release();
    if (len < 0) return -1;
    const char *ti, *tx;
    size_t tl, xl;
    int64_t t;
    int rc = -1;
    if (note_parse(pt, len, &t, &ti, &tl, &tx, &xl)) {
        if (title) copy_str(title, title_cap, ti, tl);
        if (text) copy_str(text, text_cap, tx, xl);
        /* written before the clock was set: the note itself stays as it is,
         * its item has the time (Phone 38b) */
        if (edited) *edited = sg_stamp_unset(t) ? item_time(id) : t;
        rc = 0;
    }
    sodium_memzero(pt, (size_t)len);
    free(pt);
    return rc;
}

static int cmp_edited(const void *a, const void *b)
{
    const sg_note_info_t *x = a, *y = b;
    return (x->edited < y->edited) - (x->edited > y->edited);
}

int sg_vault_list(sg_note_info_t *out, int cap)
{
    if (!sg_vault_available()) return -1;
    vault_idx_t *x = malloc(sizeof(*x));
    if (!x) return -1;
    int n = 0;
    hold();
    bool have = idx_load(x);
    release();
    if (have) {
        for (int i = 0; i < x->count && n < cap; i++) {
            uint8_t *pt = NULL;
            hold();
            int len = note_load(x->id[i], &pt);
            release();
            if (len < 0) continue;
            const char *ti, *tx;
            size_t tl, xl;
            int64_t t;
            if (note_parse(pt, len, &t, &ti, &tl, &tx, &xl)) {
                sg_note_info_t *o = &out[n++];
                o->id = x->id[i];
                o->edited = t;
                copy_str(o->title, sizeof(o->title), ti, tl);
                /* the preview: the first line of the text */
                size_t line = 0;
                while (line < xl && tx[line] != '\n') line++;
                copy_str(o->preview, sizeof(o->preview), tx, line);
            }
            sodium_memzero(pt, (size_t)len);
            free(pt);
        }
    }
    free(x);
    qsort(out, (size_t)n, sizeof(*out), cmp_edited);
    return n;
}

/* the item of a note, with the title and the time its content has */
static bool item_from(uint32_t id, const uint8_t *pt, int len)
{
    const char *ti, *tx;
    size_t tl, xl;
    int64_t t;
    char title[SG_NOTE_TITLE_MAX];
    if (!note_parse(pt, len, &t, &ti, &tl, &tx, &xl)) return true;
    copy_str(title, sizeof(title), ti, tl);
    bool ok = item_put(id, title, t) == 0;
    sodium_memzero(title, sizeof(title));
    return ok;
}

static int idx_at(const vault_idx_t *x, uint32_t id)
{
    for (int i = 0; i < x->count; i++) if (x->id[i] == id) return i;
    return -1;
}

static bool idx_drop(uint32_t id)
{
    vault_idx_t *x = malloc(sizeof(*x));
    bool ok = x && idx_load(x);
    int at = ok ? idx_at(x, id) : -1;
    if (at >= 0) {
        memmove(&x->id[at], &x->id[at + 1], (size_t)(x->count - 1 - at) * sizeof(x->id[0]));
        x->count--;
        ok = idx_save(x);
    }
    free(x);
    return ok;
}

/* the note s_going goes: every step again until all are done */
static bool deletion_finish(void)
{
    if (!file_destroy(s_going) || !idx_drop(s_going) || item_gone(s_going) != 0) return false;
    smp_storage_delete(DEL_REC);
    if (smp_storage_exists(DEL_REC)) return false;
    s_going = 0;
    ESP_LOGI(TAG, "note deleted");
    return true;
}

/* the changed note whose content is in the helper: into its file */
static bool change_finish(void)
{
    uint8_t *side = NULL, *pt = NULL, head[HEAD_LEN];
    int sl = 0, len = 0;
    int rc = file_open(0, &side, &sl, NULL);
    if (rc == -2) return false;
    bool ok = true;
    if (rc == 1 && sl > SIDE_HEAD) {
        uint32_t id = (uint32_t)side[0] | ((uint32_t)side[1] << 8) | ((uint32_t)side[2] << 16) | ((uint32_t)side[3] << 24);
        int m = file_open(id, &pt, &len, head);
        if (m == 1 && memcmp(head, side + 4, HEAD_LEN) != 0) {
            ok = item_from(id, pt, len);                /* it is there already */
        } else {
            ok = file_put(id, side + SIDE_HEAD, (size_t)(sl - SIDE_HEAD)) &&
                 item_from(id, side + SIDE_HEAD, sl - SIDE_HEAD);
        }
    }
    pt_free(side, sl);
    pt_free(pt, len);
    return ok && file_destroy(0);
}

/* What an earlier change left is finished. False: not all of it. */
static bool settle(void)
{
    if (s_settled) return true;
    uint32_t id = 0;
    size_t n = 0;
    esp_err_t err = smp_storage_load_blob(DEL_REC, &id, sizeof(id), &n);
    if (err == ESP_OK && n == sizeof(id)) s_going = id;
    else if (err == ESP_OK || smp_storage_gone(DEL_REC)) smp_storage_delete(DEL_REC);   /* it says nothing */
    if (s_going && !deletion_finish()) return false;
    s_settled = change_finish();
    return s_settled;
}

void sg_vault_close(void)
{
    s_settled = false;
    s_going = 0;
}

void sg_vault_settle(void)
{
#if CONFIG_SIMPLEGO_FILES
    if (!sg_vault_available()) return;
    if (!settle()) ESP_LOGW(TAG, "a note's last change is not finished yet");
    vault_idx_t *x = malloc(sizeof(*x));
    if (x && idx_load(x)) {
        for (int i = x->count - 1; i >= 0; i--) {
            uint32_t id = x->id[i];
            if (id == s_going || sg_files_note_has(id)) continue;
            uint8_t *pt = NULL;
            int len = 0;
            int rc = file_open(id, &pt, &len, NULL);
            if (rc == 1) {
                item_from(id, pt, len);
                ESP_LOGW(TAG, "a note was missing in the vault's Notes, added");
            }
            pt_free(pt, len);
        }
    }
    free(x);
#endif
}

/* a note's content: *len bytes in a new buffer */
static uint8_t *note_build(const char *title, const char *text, int64_t now, size_t *len)
{
    size_t tl = strnlen(title, SG_NOTE_TITLE_MAX - 1);
    size_t xl = strnlen(text, SG_NOTE_TEXT_MAX - 1);
    uint8_t *pt = malloc(NOTE_MAX);
    size_t p = 0;
    if (!pt) return NULL;
    pt[p++] = NOTE_VER;
    for (int i = 0; i < 8; i++) pt[p++] = (uint8_t)(now >> (8 * i));
    pt[p++] = (uint8_t)tl;
    pt[p++] = (uint8_t)(tl >> 8);
    memcpy(&pt[p], title, tl);
    p += tl;
    pt[p++] = (uint8_t)xl;
    pt[p++] = (uint8_t)(xl >> 8);
    memcpy(&pt[p], text, xl);
    *len = p + xl;
    return pt;
}

/* a new note: its id, its file, its item */
static int note_new(uint32_t *id, const uint8_t *pt, size_t len, const char *title, int64_t now)
{
    vault_idx_t *x = malloc(sizeof(*x));
    uint32_t nid = 0;
    bool ok = x && idx_load(x) && x->count < SG_VAULT_MAX_NOTES;
    while (ok && (nid == 0 || idx_at(x, nid) >= 0)) ok = sg_entropy_fill(&nid, sizeof(nid)) == SG_ENTROPY_OK;
    if (ok) {
        x->id[x->count++] = nid;
        ok = idx_save(x);
    }
    free(x);
    if (!ok) return -1;
    if (!file_put(nid, pt, len)) {
        if (file_destroy(nid)) idx_drop(nid);
        return -1;
    }
    *id = nid;
    if (item_put(nid, title, now) != 0) ESP_LOGW(TAG, "the new note's item is not on the card yet");
    return 0;
}

/* a note that is there: first whole into the helper */
static int note_change(uint32_t id, const uint8_t *pt, size_t len, const char *title, int64_t now)
{
    uint8_t *old = NULL, *side = malloc(SIDE_HEAD + len);
    int ol = 0, rc = -1;
    int have = side ? file_open(id, &old, &ol, side + 4) : -2;
    vault_idx_t *x = malloc(sizeof(*x));
    bool known = x && idx_load(x) && idx_at(x, id) >= 0;
    if (x && !known && have == 1 && x->count < SG_VAULT_MAX_NOTES) {
        /* its file is there: the list of ids is what is incomplete */
        x->id[x->count++] = id;
        known = idx_save(x);
    }
    free(x);
    if (known && have != -2) {
        for (int i = 0; i < 4; i++) side[i] = (uint8_t)(id >> (8 * i));
        memcpy(side + SIDE_HEAD, pt, len);
        if (file_put(0, side, SIDE_HEAD + len)) {
            /* the new text counts from here on, whatever comes */
            rc = 0;
            s_settled = false;
            bool done = file_put(id, pt, len);
            if (item_put(id, title, now) != 0) done = false;
            if (done) s_settled = file_destroy(0);
            if (!s_settled) ESP_LOGW(TAG, "the note's change is in the helper file only");
        } else {
            file_destroy(0);
        }
    }
    pt_free(old, ol);
    if (side) {
        sodium_memzero(side, SIDE_HEAD + len);
        free(side);
    }
    return rc;
}

int sg_vault_write(uint32_t *id, const char *title, const char *text)
{
    if (!id || !title || !text || !sg_vault_available()) return -1;
    int64_t now = sg_stamp_now();
    size_t len = 0;
    uint8_t *pt = note_build(title, text, now, &len);
    if (!pt) return -1;
    hold();
    int rc = -1;
    if (*id == 0) rc = note_new(id, pt, len, title, now);
    else if (settle()) rc = note_change(*id, pt, len, title, now);
    release();
    if (rc == 0) ESP_LOGI(TAG, "note saved");
    pt_free(pt, (int)len);
    return rc;
}

int sg_vault_delete(uint32_t id)
{
    if (!id || !sg_vault_available()) return -1;
    hold();
    int rc = -1;
    if (settle() && smp_storage_save_blob_sync(DEL_REC, &id, sizeof(id)) == ESP_OK) {
        /* it goes from here on, whatever comes */
        rc = 0;
        s_going = id;
        s_settled = deletion_finish();
        if (!s_settled) ESP_LOGW(TAG, "the note's deletion is not finished yet");
    }
    release();
    return rc;
}
