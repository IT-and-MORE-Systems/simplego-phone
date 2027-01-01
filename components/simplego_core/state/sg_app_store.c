/**
 * SimpleGo - sg_app_store.c
 * Apps 19: an App's sealed records by name (sg_app_store.h)
 *
 * The list: record "app_recs" of the profile, stored twice,
 *   version (1) | count | per record: id (8) | App (4) | kind | number (u32 LE)
 * id and App are the first bytes of SHA-256 (App ID, a zero, the name), and
 * of the App ID. The number counts the saves; 0: announced, nothing stored
 * yet (that is so after a cut in the first save, and it means "none").
 *
 * A large record: files "app_<id>_0.bin" and "_1.bin" (keyed 8.3 names, sealed
 * with the profile's file key), the number's lowest bit says which one
 * counts; inside: version (1) | number (u32 LE) | length (u32 LE) | data |
 * zeros up to a multiple of 4,096 bytes of the file. A file whose number is
 * not the list's is not this record: it came back with an older card.
 *
 * A small record: a pair of NVS records named after the id.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "sg_app_store.h"
#include "sg_app_store_int.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "nvs.h"
#include "sodium.h"

#include "core_platform.h"
#include "sg_cardfile.h"
#include "sg_entropy.h"
#include "sg_profile.h"
#include "sg_profile_keys.h"
#include "smp_storage.h"

static const char *TAG = "APP_STORE";

#define LIST_REC    "app_recs"
#define ID_REC      "id_seed"
#define LIST_VER    1
#define FILE_VER    1
#define HEAD        9
#define BLOCK       4096u
#define ROW         17
#define GOING       0x80u       /* in kind: its App was removed. It is there for nobody; its bytes go now or with the next wipe or save */
#define FILE_MAX    ((HEAD + SG_APP_STORE_MAX + SG_SEAL_OVERHEAD + BLOCK - 1) / BLOCK * BLOCK)

typedef struct {
    uint8_t id[8], app[4];
    uint8_t kind;
    uint32_t no;
} row_t;

typedef struct {
    int n;
    row_t r[SG_APP_STORE_RECORDS];
} list_t;

/* the rows whose file that does not count was looked at since the profile
 * was opened (a cut can leave it readable) */
static uint32_t s_looked;
static SemaphoreHandle_t s_mu;
static StaticSemaphore_t s_mu_buf;
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
/* The App host takes its steps (Get, Remove) on a task no lock waits for. So
 * the core's reset waits here: who is in a call, and nobody comes in any more
 * (sg_app_store_end). The reset puts both back. */
static int s_in;
static bool s_closed;

/* false: the profile goes, nothing is read or written any more */
static bool enter(void)
{
    portENTER_CRITICAL(&s_mux);
    bool go = !s_closed;
    if (go) s_in++;
    portEXIT_CRITICAL(&s_mux);
    return go;
}
static void leave(void)
{
    portENTER_CRITICAL(&s_mux);
    s_in--;
    portEXIT_CRITICAL(&s_mux);
}
static void lock(void)
{
    portENTER_CRITICAL(&s_mux);
    if (!s_mu) s_mu = xSemaphoreCreateMutexStatic(&s_mu_buf);
    portEXIT_CRITICAL(&s_mux);
    xSemaphoreTake(s_mu, portMAX_DELAY);
}
static void unlock(void) { xSemaphoreGive(s_mu); }
static bool closed(void)
{
    portENTER_CRITICAL(&s_mux);
    bool c = s_closed;
    portEXIT_CRITICAL(&s_mux);
    return c;
}

bool sg_app_store_end(uint32_t ms)
{
    portENTER_CRITICAL(&s_mux);
    s_closed = true;
    portEXIT_CRITICAL(&s_mux);
    for (uint32_t t = 0;; t += 5) {
        portENTER_CRITICAL(&s_mux);
        int in = s_in;
        portEXIT_CRITICAL(&s_mux);
        if (in == 0) return true;
        if (t >= ms) return false;
        vTaskDelay(pdMS_TO_TICKS(5) ? pdMS_TO_TICKS(5) : 1);
    }
}

static void put32(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i)); }
static uint32_t get32(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

/* ---- the list ---- */

static bool list_load(list_t *l)
{
    uint8_t b[2 + ROW * SG_APP_STORE_RECORDS];
    size_t n = 0;
    memset(l, 0, sizeof(*l));
    esp_err_t e = smp_storage_load_pair(LIST_REC, b, sizeof(b), &n);
    if (e == ESP_ERR_NVS_NOT_FOUND) return sg_profile_is_open();
    if (e != ESP_OK || n < 2 || b[0] != LIST_VER || b[1] > SG_APP_STORE_RECORDS || n != 2u + b[1] * (size_t)ROW) return false;
    l->n = b[1];
    for (int i = 0; i < l->n; i++) {
        const uint8_t *p = b + 2 + i * ROW;
        memcpy(l->r[i].id, p, 8);
        memcpy(l->r[i].app, p + 8, 4);
        l->r[i].kind = p[12];
        l->r[i].no = get32(p + 13);
    }
    return true;
}

static bool list_save(const list_t *l)
{
    uint8_t b[2 + ROW * SG_APP_STORE_RECORDS];
    b[0] = LIST_VER;
    b[1] = (uint8_t)l->n;
    for (int i = 0; i < l->n; i++) {
        uint8_t *p = b + 2 + i * ROW;
        memcpy(p, l->r[i].id, 8);
        memcpy(p + 8, l->r[i].app, 4);
        p[12] = l->r[i].kind;
        put32(p + 13, l->r[i].no);
    }
    return smp_storage_save_pair(LIST_REC, b, 2u + (size_t)l->n * ROW) == ESP_OK;
}

static bool row_key(const char *app, const char *name, row_t *k)
{
    uint8_t h[32];
    char in[128];
    if (!app || !app[0] || !name || !name[0]) return false;
    int n = snprintf(in, sizeof(in), "%s%c%s", app, '\0', name);
    if (n <= 0 || n >= (int)sizeof(in)) return false;
    memset(k, 0, sizeof(*k));
    crypto_hash_sha256(h, (const uint8_t *)in, (size_t)n);
    memcpy(k->id, h, 8);
    crypto_hash_sha256(h, (const uint8_t *)app, strlen(app));
    memcpy(k->app, h, 4);
    return true;
}

static row_t *row_find(list_t *l, const row_t *k)
{
    for (int i = 0; i < l->n; i++) {
        if (memcmp(l->r[i].id, k->id, 8) == 0) return &l->r[i];
    }
    return NULL;
}

/* ---- small ones ---- */

static void small_name(const row_t *r, char out[16])
{
    snprintf(out, 16, "as_%02x%02x%02x%02x%02x", r->id[0], r->id[1], r->id[2], r->id[3], r->id[4]);
}

static int small_load(const row_t *r, uint8_t *buf, size_t cap, size_t *len)
{
    char key[16];
    uint8_t b[SG_APP_STORE_SMALL_MAX];
    size_t n = 0;
    small_name(r, key);
    if (smp_storage_load_pair(key, b, sizeof(b), &n) != ESP_OK) return SG_APP_STORE_NOT_NOW;
    *len = n < cap ? n : cap;
    memcpy(buf, b, *len);
    sodium_memzero(b, sizeof(b));
    return n > cap ? SG_APP_STORE_LONG : SG_APP_STORE_OK;
}

static bool small_destroy(const row_t *r)
{
    char key[16], two[17];
    small_name(r, key);
    snprintf(two, sizeof(two), "%s2", key);
    return smp_storage_delete_blob(key) == ESP_OK && smp_storage_delete_blob(two) == ESP_OK;
}

/* ---- large ones ---- */

static bool file_path(const row_t *r, unsigned which, char path[64], char n83[13])
{
    char logical[32];
    snprintf(logical, sizeof(logical), "app_%08lx%08lx_%u.bin", (unsigned long)get32(r->id), (unsigned long)get32(r->id + 4), which & 1);
    if (!sg_profile_file_name(logical, n83)) return false;
    snprintf(path, 64, "%s/%s", SG_PROFILE_DATA_DIR, n83);
    return true;
}

static int large_load(const row_t *r, uint8_t *buf, size_t cap, size_t *len)
{
    char path[64], n83[13];
    uint8_t *raw = NULL;
    size_t size = 0;
    int rc = SG_APP_STORE_NOT_NOW;
    if (!file_path(r, r->no, path, n83) || !sg_platform_storage_lock(3000)) return rc;
    int got = sg_cardfile_get(path, FILE_MAX, &raw, &size);
    sg_platform_storage_unlock();
    if (got != 1) return rc;
    if (size > SG_SEAL_OVERHEAD + HEAD) {
        size_t n = size - SG_SEAL_OVERHEAD;
        uint8_t *pt = heap_caps_malloc(n, MALLOC_CAP_SPIRAM);
        if (pt && sg_profile_file_open(n83, raw, size, pt) == 0 && pt[0] == FILE_VER && get32(pt + 1) == r->no) {
            size_t l = get32(pt + 5);
            if (l <= n - HEAD) {
                *len = l < cap ? l : cap;
                memcpy(buf, pt + HEAD, *len);
                rc = l > cap ? SG_APP_STORE_LONG : SG_APP_STORE_OK;
            }
        }
        if (pt) {
            sodium_memzero(pt, n);
            heap_caps_free(pt);
        }
    }
    free(raw);
    return rc;
}

/* The file that does not count (any more): without its first bytes, the
 * nonce, nobody can read it, not even with the profile's key. It keeps its
 * place on the card for the next save. True: it is so, or there is none. */
static bool file_blunt(const row_t *r, unsigned which)
{
    char path[64], n83[13];
    uint8_t head[64];
    if (!file_path(r, which, path, n83) || !sg_platform_storage_lock(3000)) return false;
    int there = sg_cardfile_is(path, NULL);
    bool ok = there == 0;
    FILE *f = there == 1 ? fopen(path, "r+b") : NULL;
    if (f) {
        ok = fread(head, 1, SG_CARDFILE_GONE_LEN, f) == SG_CARDFILE_GONE_LEN &&
             memcmp(head, SG_CARDFILE_GONE, SG_CARDFILE_GONE_LEN) == 0;
        if (!ok && fseek(f, 0, SEEK_SET) == 0) {
            randombytes_buf(head, sizeof(head));
            memcpy(head, SG_CARDFILE_GONE, SG_CARDFILE_GONE_LEN);
            ok = fwrite(head, 1, sizeof(head), f) == sizeof(head) && sg_cardfile_sync(f);
        }
        fclose(f);
    }
    sg_platform_storage_unlock();
    return ok;
}

static void look(const list_t *l, const row_t *r)
{
    uint32_t bit = 1u << (r - l->r);
    if (!(s_looked & bit) && file_blunt(r, r->no + 1)) s_looked |= bit;
}

static bool large_save(row_t *r, list_t *l, const uint8_t *data, size_t len)
{
    char path[64], n83[13];
    row_t next = *r;
    next.no = r->no + 1 ? r->no + 1 : 1;
    if ((next.no & 1) == (r->no & 1)) next.no++;            /* never into the file that counts */
    size_t size = (HEAD + len + SG_SEAL_OVERHEAD + BLOCK - 1) / BLOCK * BLOCK, n = size - SG_SEAL_OVERHEAD;
    uint8_t *pt = heap_caps_calloc(1, n, MALLOC_CAP_SPIRAM), *ct = heap_caps_malloc(size, MALLOC_CAP_SPIRAM);
    bool ok = pt && ct && file_path(&next, next.no, path, n83);
    if (ok) {
        pt[0] = FILE_VER;
        put32(pt + 1, next.no);
        put32(pt + 5, (uint32_t)len);
        memcpy(pt + HEAD, data, len);
        ok = sg_profile_file_seal(n83, pt, n, ct) == 0;
    }
    if (ok) ok = sg_platform_storage_lock(3000);
    if (ok) {
        mkdir(SG_PROFILE_DATA_DIR, 0755);
        ok = sg_cardfile_put(path, ct, size);
        sg_platform_storage_unlock();
    }
    if (pt) {
        sodium_memzero(pt, n);
        heap_caps_free(pt);
    }
    if (ct) heap_caps_free(ct);
    if (!ok) return false;
    row_t was = *r;
    *r = next;
    if (!list_save(l)) {
        *r = was;
        return false;
    }
    s_looked &= ~(1u << (r - l->r));
    if (!closed()) look(l, r);          /* a lock waits: the next load does it */
    return true;
}

static bool large_destroy(const row_t *r)
{
    bool ok = true;
    for (unsigned i = 0; i < 2 && ok; i++) {
        char path[64], n83[13];
        ok = file_path(r, i, path, n83) && sg_platform_storage_lock(3000);
        if (!ok) break;
        ok = sg_cardfile_destroy(path);
        sg_platform_storage_unlock();
    }
    return ok;
}

static bool destroy(const row_t *r)
{
    return (r->kind & ~GOING) == SG_APP_STORE_SMALL ? small_destroy(r) : large_destroy(r);
}

/* ---- the calls ---- */

static int store_load_in(const char *app_id, const char *name, uint8_t *buf, size_t cap, size_t *len)
{
    row_t k;
    if (!buf || !cap || !len || !row_key(app_id, name, &k)) return SG_APP_STORE_ARG;
    *len = 0;
    list_t *l = heap_caps_malloc(sizeof(*l), MALLOC_CAP_SPIRAM);
    if (!l) return SG_APP_STORE_NOT_NOW;
    lock();
    int rc = SG_APP_STORE_NOT_NOW;
    if (list_load(l)) {
        row_t *r = row_find(l, &k);
        rc = !r || !r->no || (r->kind & GOING) ? SG_APP_STORE_NONE
             : r->kind == SG_APP_STORE_SMALL ? small_load(r, buf, cap, len) : large_load(r, buf, cap, len);
        if (rc == SG_APP_STORE_OK && r->kind == SG_APP_STORE_LARGE) look(l, r);
    }
    unlock();
    heap_caps_free(l);
    return rc;
}

int sg_app_store_load(const char *app_id, const char *name, uint8_t *buf, size_t cap, size_t *len)
{
    if (!enter()) return SG_APP_STORE_NOT_NOW;
    int rc = store_load_in(app_id, name, buf, cap, len);
    leave();
    return rc;
}

static int store_save_in(const char *app_id, const char *name, const uint8_t *buf, size_t len, sg_app_store_kind_t kind)
{
    row_t k;
    const size_t max = kind == SG_APP_STORE_SMALL ? SG_APP_STORE_SMALL_MAX : SG_APP_STORE_MAX;
    if (!buf || !len || len > max || !row_key(app_id, name, &k)) return SG_APP_STORE_ARG;
    uint8_t *own = heap_caps_malloc(len, MALLOC_CAP_SPIRAM);        /* before anything waits */
    if (own) memcpy(own, buf, len);
    list_t *l = own ? heap_caps_malloc(sizeof(*l), MALLOC_CAP_SPIRAM) : NULL;
    int rc = SG_APP_STORE_NOT_NOW;
    lock();
    if (l && list_load(l)) {
        row_t *r = row_find(l, &k);
        bool ok = true;
        if (!r && l->n < SG_APP_STORE_RECORDS) {
            /* announced first, so that whatever follows can be found */
            k.kind = (uint8_t)kind;
            r = &l->r[l->n++];
            *r = k;
            ok = list_save(l);
        }
        if (r && (r->kind & GOING)) {       /* begun anew: what an earlier Remove left goes first */
            ok = destroy(r);
            if (ok) {
                *r = k;
                r->kind = (uint8_t)kind;
                ok = list_save(l);
            }
        }
        if (ok && (!r || r->kind != kind)) {
            rc = SG_APP_STORE_ARG;
            ok = false;
        }
        if (ok && kind == SG_APP_STORE_SMALL) {
            char key[16];
            small_name(r, key);
            ok = smp_storage_save_pair(key, own, len) == ESP_OK;
            if (ok && !r->no) {
                r->no = 1;
                ok = list_save(l);
            }
        } else if (ok) {
            ok = large_save(r, l, own, len);
        }
        if (ok) rc = SG_APP_STORE_OK;
    }
    unlock();
    if (own) {
        sodium_memzero(own, len);
        heap_caps_free(own);
    }
    if (l) heap_caps_free(l);
    if (rc == SG_APP_STORE_NOT_NOW) ESP_LOGW(TAG, "a record of an App was not stored");
    return rc;
}

int sg_app_store_save(const char *app_id, const char *name, const uint8_t *buf, size_t len, sg_app_store_kind_t kind)
{
    if (!enter()) return SG_APP_STORE_NOT_NOW;
    int rc = store_save_in(app_id, name, buf, len, kind);
    leave();
    return rc;
}

static int store_wipe_in(const char *app_id)
{
    row_t k;
    if (!row_key(app_id, "x", &k)) return SG_APP_STORE_ARG;
    list_t *l = heap_caps_malloc(sizeof(*l), MALLOC_CAP_SPIRAM);
    if (!l) return SG_APP_STORE_NOT_NOW;
    lock();
    bool ok = list_load(l), mark = false;
    int at = 0, gone = 0;
    /* one write decides: from here on none of them is there, whatever comes between */
    for (int i = 0; ok && i < l->n; i++) {
        if (memcmp(l->r[i].app, k.app, sizeof(k.app)) != 0 || (l->r[i].kind & GOING)) continue;
        l->r[i].kind |= GOING;
        mark = true;
    }
    if (ok && mark) ok = list_save(l);
    for (int i = 0; ok && i < l->n; i++) {
        if (closed()) {             /* a lock: the rest is done when Remove goes on */
            ok = false;
            break;
        }
        const row_t r = l->r[i];
        if (memcmp(r.app, k.app, sizeof(r.app)) == 0) {
            ok = destroy(&r);
            gone++;
        } else {
            l->r[at++] = r;
        }
    }
    if (ok && gone) {
        l->n = at;
        s_looked = 0;               /* the rows moved */
        ok = list_save(l);
    }
    unlock();
    heap_caps_free(l);
    ESP_LOGI(TAG, "an App's records: %d %s", gone, ok ? "destroyed" : "looked at, not all destroyed");
    return ok ? SG_APP_STORE_OK : SG_APP_STORE_NOT_NOW;
}

int sg_app_store_wipe(const char *app_id)
{
    if (!enter()) return SG_APP_STORE_NOT_NOW;
    int rc = store_wipe_in(app_id);
    leave();
    return rc;
}

static int store_own_files_in(char (*out)[13], int cap)
{
    list_t *l = heap_caps_malloc(sizeof(*l), MALLOC_CAP_SPIRAM);
    if (!l) return -1;
    lock();
    int n = list_load(l) ? 0 : -1;
    for (int i = 0; n >= 0 && i < l->n; i++) {
        if ((l->r[i].kind & ~GOING) != SG_APP_STORE_LARGE) continue;
        for (unsigned w = 0; w < 2 && n < cap; w++) {
            char path[64];
            if (file_path(&l->r[i], w, path, out[n])) n++;
        }
    }
    unlock();
    heap_caps_free(l);
    return n;
}

int sg_app_store_own_files(char (*out)[13], int cap)
{
    if (!enter()) return -1;
    int rc = store_own_files_in(out, cap);
    leave();
    return rc;
}

/* ---- the identity ---- */

static bool identity(uint8_t pk[32], uint8_t sk[64])
{
    if (!enter()) return false;
    uint8_t seed[32];
    size_t n = 0;
    lock();
    esp_err_t e = smp_storage_load_pair(ID_REC, seed, sizeof(seed), &n);
    if (e == ESP_ERR_NVS_NOT_FOUND) {
        n = sizeof(seed);
        e = sg_entropy_fill(seed, sizeof(seed)) == SG_ENTROPY_OK ? smp_storage_save_pair(ID_REC, seed, sizeof(seed)) : ESP_FAIL;
    }
    unlock();
    bool ok = e == ESP_OK && n == sizeof(seed);
    if (ok) crypto_sign_seed_keypair(pk, sk, seed);
    sodium_memzero(seed, sizeof(seed));
    leave();
    return ok;
}

int sg_app_identity(uint8_t pk[32])
{
    uint8_t sk[64];
    bool ok = identity(pk, sk);
    sodium_memzero(sk, sizeof(sk));
    return ok ? 0 : -1;
}

int sg_app_identity_sign(const uint8_t *msg, size_t n, uint8_t sig[64])
{
    uint8_t pk[32], sk[64];
    bool ok = identity(pk, sk) && crypto_sign_detached(sig, NULL, msg, n, sk) == 0;
    sodium_memzero(sk, sizeof(sk));
    return ok ? 0 : -1;
}
