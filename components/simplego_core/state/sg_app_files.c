/**
 * SimpleGo - sg_app_files.c
 * Apps 19: the files of the Vault for an App (sg_app_files.h)
 *
 * sg_meta_clean() writes a clean copy from its first byte to its last, and an
 * App wants bytes when it needs them. So the cleaning runs on a task that
 * fills one buffer and waits until it is empty: the reader takes from it.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "sg_app_files.h"

#include <stdatomic.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "sodium.h"

#include "sdkconfig.h"
#include "sg_files.h"
#include "sg_meta.h"
#include "sg_name.h"

#if CONFIG_SIMPLEGO_FILES

static const char *TAG = "APP_FILES";

#define PIECE       16384u
#define STACK       (12 * 1024)     /* PSRAM: reading writes no flash; as the picture task */
#define PRIO        3
#define ASK_MS      20u

/* a source over the stored file: forward reads go on, a step back begins
 * again (as sg_files.c does it for itself) */
typedef struct {
    sg_files_reader_t *r;
    uint64_t pos;
    int rc;                         /* the first thing that went wrong, SG_FILES_* */
    atomic_bool quit;               /* asked before every block */
    uint8_t skip[1024];
} src_t;

typedef struct {
    uint32_t id;
    bool clean;
    uint8_t ftype;
    uint64_t in_size;               /* the stored file's */
    uint64_t pos;                   /* of what the App reads */
    src_t src;
    /* the cleaning task */
    TaskHandle_t task;
    SemaphoreHandle_t full, empty;
    atomic_bool has, done, gone;
    bool count;                     /* only its length is asked for */
    uint8_t *buf;                   /* PIECE */
    size_t n, at;                   /* what is in it, what was taken */
    uint64_t total;
    int rc;                         /* sg_meta_err_t */
} open_t;

static open_t *s_o;                 /* PSRAM */
static SemaphoreHandle_t s_mu;
static StaticSemaphore_t s_mu_buf;
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
/* the last clean length: it costs a run through the file */
static struct { uint32_t id; uint64_t in_size, out_size; } s_len;

static void lock(void)
{
    portENTER_CRITICAL(&s_mux);
    if (!s_mu) s_mu = xSemaphoreCreateMutexStatic(&s_mu_buf);
    portEXIT_CRITICAL(&s_mux);
    xSemaphoreTake(s_mu, portMAX_DELAY);
}
static void unlock(void) { xSemaphoreGive(s_mu); }

/* what was read does not open: damaged, or read wrongly this once. A file is
 * given up for good only when a second look says the same (twice()). */
#define DAMAGED     100

static int res(int files_rc)
{
    switch (files_rc) {
    case SG_FILES_OK:            return SG_APP_FILE_OK;
    case SG_FILES_ERR_NOT_FOUND: return SG_APP_FILE_GONE;
    case SG_FILES_ERR_AUTH:      return DAMAGED;
    default:                     return SG_APP_FILE_NOT_NOW;
    }
}

/* ---- the source ---- */

static int src_fill(src_t *s, uint8_t *b, size_t n)
{
    while (n) {
        size_t got = 0;
        if (atomic_load(&s->quit)) return -1;
        int rc = sg_files_reader_read(s->r, b, n < 4096 ? n : 4096, &got);
        if (rc == SG_FILES_OK && got == 0) rc = SG_FILES_ERR_AUTH;      /* shorter than it says */
        if (rc != SG_FILES_OK) {
            if (!s->rc) s->rc = rc;
            return -1;
        }
        b += got;
        n -= got;
        s->pos += got;
    }
    return 0;
}

static int src_read(void *ctx, uint64_t off, uint8_t *b, size_t n)
{
    open_t *o = ctx;
    src_t *s = &o->src;
    if (atomic_load(&s->quit)) return -1;
    if (off < s->pos) {
        int rc = sg_files_reader_rewind(s->r);
        if (rc != SG_FILES_OK) {
            if (!s->rc) s->rc = rc;
            return -1;
        }
        s->pos = 0;
    }
    while (s->pos < off) {
        size_t k = off - s->pos < sizeof(s->skip) ? (size_t)(off - s->pos) : sizeof(s->skip);
        if (src_fill(s, s->skip, k)) return -1;
    }
    return src_fill(s, b, n);
}

/* ---- the cleaning task ---- */

static bool hand_over(open_t *o)
{
    atomic_store(&o->has, true);
    xSemaphoreGive(o->full);
    while (atomic_load(&o->has)) {
        if (atomic_load(&o->src.quit)) return false;
        xSemaphoreTake(o->empty, pdMS_TO_TICKS(100));
    }
    o->n = o->at = 0;
    return true;
}

static int sink(void *ctx, const uint8_t *d, size_t n)
{
    open_t *o = ctx;
    o->total += n;
    while (n && !o->count) {
        size_t k = n < PIECE - o->n ? n : PIECE - o->n;
        memcpy(o->buf + o->n, d, k);
        o->n += k;
        d += k;
        n -= k;
        if (o->n == PIECE && !hand_over(o)) return -1;
    }
    return atomic_load(&o->src.quit) ? -1 : 0;
}

static void clean_task(void *arg)
{
    open_t *o = arg;
    sg_meta_src_t src = { .size = o->in_size, .read = src_read, .ctx = o };
    sg_meta_out_t out = { .write = sink, .ctx = o };
    o->rc = sg_meta_clean((sg_ftype_t)o->ftype, &src, &out);
    if (o->rc == SG_META_OK && o->n) hand_over(o);
    atomic_store(&o->done, true);
    xSemaphoreGive(o->full);
    atomic_store(&o->gone, true);
    vTaskSuspend(NULL);             /* close_now() deletes it */
}

/* ---- open and close ---- */

static void close_now(void)
{
    open_t *o = s_o;
    s_o = NULL;
    if (!o) return;
    if (o->task) {
        atomic_store(&o->src.quit, true);
        /* it ends within the block it reads */
        while (!atomic_load(&o->gone)) {
            xSemaphoreGive(o->empty);
            vTaskDelay(pdMS_TO_TICKS(2));
        }
        vTaskDeleteWithCaps(o->task);
    }
    if (o->src.r) sg_files_reader_close(o->src.r);
    if (o->full) vSemaphoreDelete(o->full);
    if (o->empty) vSemaphoreDelete(o->empty);
    if (o->buf) {
        sodium_memzero(o->buf, PIECE);
        heap_caps_free(o->buf);
    }
    sodium_memzero(o, sizeof(*o));
    heap_caps_free(o);
}

/* by its bytes, not by how it was sent: a photo sent as a file has its place
 * in it all the same */
static bool has_details(const sg_files_node_t *n)
{
    if (n->ftype == SG_FT_UNCHECKED) return true;       /* nobody has looked yet: not without a look (clean_res) */
    int a = sg_ftype_area((sg_ftype_t)n->ftype, SG_XFTP_KIND_FILE);
    return (a == SG_AREA_PHOTOS || a == SG_AREA_VIDEOS) && n->mark != SG_MARK_CLEAN;
}

/* the file from its first byte; count: only to learn a clean one's length */
static int open_file(const sg_files_node_t *n, bool clean, bool count)
{
    close_now();
    open_t *o = heap_caps_calloc(1, sizeof(*o), MALLOC_CAP_SPIRAM);
    if (!o) return SG_APP_FILE_NOT_NOW;
    s_o = o;
    o->id = n->id;
    o->clean = clean;
    o->count = count;
    o->in_size = n->size;
    o->ftype = n->ftype;
    int rc = res(sg_files_reader_open(n->id, &o->src.r, NULL));
    if (rc == SG_APP_FILE_OK && clean) {
        o->buf = count ? NULL : heap_caps_malloc(PIECE, MALLOC_CAP_SPIRAM);
        o->full = xSemaphoreCreateBinary();
        o->empty = xSemaphoreCreateBinary();
        if ((!o->buf && !count) || !o->full || !o->empty ||
            xTaskCreatePinnedToCoreWithCaps(clean_task, "app_file", STACK, o, PRIO, &o->task, 0, MALLOC_CAP_SPIRAM) != pdPASS) {
            o->task = NULL;
            rc = SG_APP_FILE_NOT_NOW;
        }
    }
    if (rc != SG_APP_FILE_OK) close_now();
    return rc;
}

/* wait until the task has something, or is done */
static bool wait_for(open_t *o, bool (*stop)(void *ctx), void *ctx)
{
    while (!atomic_load(&o->has) && !atomic_load(&o->done)) {
        if (stop && stop(ctx)) return false;
        xSemaphoreTake(o->full, pdMS_TO_TICKS(ASK_MS));
    }
    return !(stop && stop(ctx));
}

/* the task is done without all of it: why */
static int clean_res(const open_t *o)
{
    if (o->rc == SG_META_OK) return SG_APP_FILE_OK;
    if (o->src.rc) return res(o->src.rc);
    if (o->ftype == SG_FT_UNCHECKED) return SG_APP_FILE_NOT_NOW;    /* its bytes are looked at soon */
    /* a picture whose details cannot be taken out is never sent as it is */
    return o->rc == SG_META_ERR_FORMAT || o->rc == SG_META_ERR_UNSUPPORTED || o->rc == SG_META_ERR_TOO_LARGE ? SG_APP_FILE_GONE
                                                                                                           : SG_APP_FILE_NOT_NOW;
}

/* ---- the calls ---- */

int sg_app_files_list(sg_app_file_t *out, int cap)
{
    if (!out || cap <= 0) return 0;
    int n = 0;
    sg_files_node_t *f = heap_caps_malloc((size_t)cap * sizeof(*f), MALLOC_CAP_SPIRAM);
    if (!f) return 0;
    int k = sg_files_recent_files(f, cap);
    for (int i = 0; i < k; i++) {
        out[n] = (sg_app_file_t){ .id = f[i].id, .size = f[i].size, .details = has_details(&f[i]) };
        sg_name_fit(out[n].name, sizeof(out[n].name), f[i].name, false);
        n++;
    }
    sodium_memzero(f, (size_t)cap * sizeof(*f));
    heap_caps_free(f);
    return n;
}

static int find(uint32_t id, sg_files_node_t *n)
{
    int rc = sg_files_get(id, n);
    if (rc == SG_FILES_OK && (n->folder || n->area == SG_AREA_NOTES)) rc = SG_FILES_ERR_NOT_FOUND;
    return res(rc);
}

static int size_once(uint32_t id, bool clean, uint64_t *size, bool (*stop)(void *ctx), void *ctx)
{
    sg_files_node_t n;
    int rc = size ? find(id, &n) : SG_APP_FILE_NOT_NOW;
    if (rc != SG_APP_FILE_OK) return rc;
    if (!clean || !has_details(&n)) {
        *size = n.size;
        return SG_APP_FILE_OK;
    }
    lock();
    if (s_len.id == id && s_len.in_size == n.size) {
        *size = s_len.out_size;
    } else {
        rc = open_file(&n, true, true);
        if (rc == SG_APP_FILE_OK) {
            rc = wait_for(s_o, stop, ctx) ? clean_res(s_o) : SG_APP_FILE_NOT_NOW;
            if (rc == SG_APP_FILE_OK) {
                *size = s_len.out_size = s_o->total;
                s_len.id = id;
                s_len.in_size = n.size;
            }
            close_now();
        }
    }
    unlock();
    return rc;
}

int sg_app_file_size(uint32_t id, bool clean, uint64_t *size, bool (*stop)(void *ctx), void *ctx)
{
    int rc = size_once(id, clean, size, stop, ctx);
    if (rc == DAMAGED) rc = size_once(id, clean, size, stop, ctx);
    return rc == DAMAGED ? SG_APP_FILE_GONE : rc;
}

static int read_once(uint32_t id, bool clean, uint64_t off, uint8_t *buf, size_t n, bool (*stop)(void *ctx), void *ctx)
{
    sg_files_node_t f;
    int rc = buf || !n ? find(id, &f) : SG_APP_FILE_NOT_NOW;
    if (rc != SG_APP_FILE_OK) return rc;
    clean = clean && has_details(&f);
    if (!clean && off + n > f.size) return SG_APP_FILE_GONE;
    lock();
    if (!s_o || s_o->id != id || s_o->clean != clean || s_o->in_size != f.size || off < s_o->pos || s_o->count)
        rc = open_file(&f, clean, false);
    open_t *o = s_o;
    if (rc == SG_APP_FILE_OK && !clean) {
        /* in steps, so that a stop is seen */
        while (rc == SG_APP_FILE_OK && o->pos < off + n) {
            bool skip = o->pos < off;
            uint64_t left = (skip ? off : off + n) - o->pos;
            size_t k = left < (skip ? sizeof(o->src.skip) : 4096) ? (size_t)left : skip ? sizeof(o->src.skip) : 4096;
            if (stop && stop(ctx)) rc = SG_APP_FILE_NOT_NOW;
            else if (src_fill(&o->src, skip ? o->src.skip : buf + (o->pos - off), k)) rc = res(o->src.rc);
            else o->pos += k;
        }
    } else if (rc == SG_APP_FILE_OK) {
        while (rc == SG_APP_FILE_OK && o->pos < off + n) {
            if (!wait_for(o, stop, ctx)) {
                rc = SG_APP_FILE_NOT_NOW;
            } else if (!atomic_load(&o->has)) {
                rc = clean_res(o);
                if (rc == SG_APP_FILE_OK) rc = SG_APP_FILE_GONE;        /* there is no more of it */
            } else {
                uint64_t left = (o->pos < off ? off : off + n) - o->pos;
                size_t k = o->n - o->at < left ? o->n - o->at : (size_t)left;
                if (o->pos >= off) memcpy(buf + (o->pos - off), o->buf + o->at, k);
                o->at += k;
                o->pos += k;
                if (o->at == o->n) {
                    atomic_store(&o->has, false);
                    xSemaphoreGive(o->empty);
                }
            }
        }
    }
    if (rc != SG_APP_FILE_OK) close_now();
    unlock();
    return rc;
}

int sg_app_file_read(uint32_t id, bool clean, uint64_t off, uint8_t *buf, size_t n, bool (*stop)(void *ctx), void *ctx)
{
    int rc = read_once(id, clean, off, buf, n, stop, ctx);
    if (rc == DAMAGED) rc = read_once(id, clean, off, buf, n, stop, ctx);      /* from its first byte */
    if (rc == DAMAGED) rc = SG_APP_FILE_GONE;
    if (rc == SG_APP_FILE_GONE) ESP_LOGW(TAG, "a file of the Vault is gone or cannot be used");
    return rc;
}

void sg_app_file_close(void)
{
    lock();
    close_now();
    sodium_memzero(&s_len, sizeof(s_len));
    unlock();
}

#else

int sg_app_files_list(sg_app_file_t *out, int cap) { (void)out; (void)cap; return 0; }
int sg_app_file_size(uint32_t id, bool clean, uint64_t *size, bool (*stop)(void *ctx), void *ctx)
{
    (void)id; (void)clean; (void)size; (void)stop; (void)ctx;
    return SG_APP_FILE_NOT_NOW;
}
int sg_app_file_read(uint32_t id, bool clean, uint64_t off, uint8_t *buf, size_t n, bool (*stop)(void *ctx), void *ctx)
{
    (void)id; (void)clean; (void)off; (void)buf; (void)n; (void)stop; (void)ctx;
    return SG_APP_FILE_NOT_NOW;
}
void sg_app_file_close(void) {}

#endif
