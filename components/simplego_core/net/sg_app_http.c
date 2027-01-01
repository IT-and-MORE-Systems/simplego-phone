/**
 * SimpleGo - sg_app_http.c
 * Apps 19: an App's request over Tor (see sg_app_http.h).
 *
 * A slot is a task with what it needs for one request. Caller and task each
 * hold it; whoever lets go last wipes it, and only after that it is free.
 * They talk through two binary semaphores and flags; a semaphore only says
 * "look", the flags say what is so, so one too many does no harm.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "sg_app_http.h"
#include "sg_app_http_int.h"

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

#include "sg_crypto.h"
#include "sg_http1.h"
#include "sg_transport.h"
#include "sg_transport_core.h"

static const char *TAG = "APP_HTTP";

#define SLOTS       3
#define STACK       8192            /* PSRAM: it writes no flash */
#define PRIO        3
#define STEP_MS     250u            /* one wait for the stream: a stop is seen within it */
#define OPEN_MAX_MS 60000u          /* a place is not held longer than this by an opening nobody waits for any more */

typedef struct {
    TaskHandle_t task;
    SemaphoreHandle_t go, look;     /* to the task, to the caller */
    atomic_int held;                /* by how many of the two */
    atomic_bool free;               /* wiped, nobody has it */
    atomic_bool job, stop, want, piece, done, gone;
    /* the request; the caller's until job is set */
    char host[SG_ONION_NAME_MAX];
    uint16_t port;
    sg_stream_isolation_t iso;
    char head[SG_HTTP1_REQ_MAX];
    int head_n;
    size_t len, piece_n;
    int64_t until_us;
    uint8_t *buf;                   /* SG_APP_HTTP_PIECE */
    uint8_t *ans;
    size_t ans_cap;
    sg_http1_t h;
    int rc;
} slot_t;

static slot_t *s_slot[SLOTS];       /* PSRAM, made when first needed */
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static atomic_bool s_quit;

const char *sg_app_http_err_name(int rc)
{
    static const char *const n[] = { "ok", "bad argument", "not in Tor mode", "no answer", "stopped", "busy", "answer too long", "no memory" };
    return rc <= 0 && rc > -(int)(sizeof(n) / sizeof(n[0])) ? n[-rc] : "?";
}

/* one of the two is done with the slot */
static void let_go(slot_t *s)
{
    if (atomic_fetch_sub(&s->held, 1) != 1) return;
    sodium_memzero(s->buf, SG_APP_HTTP_PIECE);
    if (s->ans) {
        sodium_memzero(s->ans, s->ans_cap ? s->ans_cap : 1);
        heap_caps_free(s->ans);
        s->ans = NULL;
    }
    sodium_memzero(s->head, sizeof(s->head));
    sodium_memzero(s->host, sizeof(s->host));
    sodium_memzero(&s->iso, sizeof(s->iso));
    sodium_memzero(&s->h, sizeof(s->h));
    atomic_store(&s->free, true);
}

/* ---- the task's side ---- */

static bool over(const slot_t *s)
{
    return atomic_load(&s->stop) || atomic_load(&s_quit) || esp_timer_get_time() >= s->until_us;
}

static bool send_all(slot_t *s, const sg_transport_t *net, sg_stream_t *st, const uint8_t *b, size_t n)
{
    while (n) {
        if (over(s)) return false;
        int w = net->write(st, b, n, STEP_MS);
        if (w == SG_STREAM_TIMEOUT) continue;
        if (w < 0) return false;
        b += w;
        n -= (size_t)w;
    }
    return true;
}

/* the next piece of the body from the caller into buf */
static bool next_piece(slot_t *s)
{
    atomic_store(&s->piece, false);
    atomic_store(&s->want, true);
    xSemaphoreGive(s->look);
    while (!atomic_load(&s->piece)) {
        if (over(s)) return false;
        xSemaphoreTake(s->go, pdMS_TO_TICKS(STEP_MS));
    }
    return !atomic_load(&s->stop);
}

static int serve(slot_t *s)
{
    const sg_transport_t *net = sg_core_net();
    sg_stream_t *st = NULL;
    int64_t left = (s->until_us - esp_timer_get_time()) / 1000;
    if (over(s) || left <= 0) return SG_APP_HTTP_E_STOPPED;
    sg_stream_opts_t o = { .isolation = s->iso,
                           .connect_timeout_ms = left < OPEN_MAX_MS ? (uint32_t)left : OPEN_MAX_MS };
    /* in direct mode an onion name is never opened, here as anywhere */
    if (net->open(s->host, s->port, &o, &st) != SG_STREAM_OK) return SG_APP_HTTP_E_NO_ANSWER;
    bool ok = send_all(s, net, st, (const uint8_t *)s->head, (size_t)s->head_n);
    for (size_t off = 0; ok && off < s->len; off += s->piece_n) {
        ok = next_piece(s) && send_all(s, net, st, s->buf, s->piece_n);
    }
    sodium_memzero(s->buf, SG_APP_HTTP_PIECE);
    sg_http1_begin(&s->h, s->ans, s->ans_cap);
    sg_http1_res_t r = SG_HTTP1_MORE;
    while (ok && r == SG_HTTP1_MORE && !over(s)) {
        int n = net->read(st, s->buf, SG_APP_HTTP_PIECE, STEP_MS);
        if (n == SG_STREAM_TIMEOUT) continue;
        if (n <= 0) break;
        r = sg_http1_feed(&s->h, s->buf, (size_t)n);
    }
    net->close(st);
    return r == SG_HTTP1_DONE ? SG_APP_HTTP_OK : r == SG_HTTP1_TOO_LARGE ? SG_APP_HTTP_E_TOO_LARGE : SG_APP_HTTP_E_NO_ANSWER;
}

static void slot_task(void *arg)
{
    slot_t *s = arg;
    while (!atomic_load(&s_quit)) {
        xSemaphoreTake(s->go, portMAX_DELAY);
        if (!atomic_exchange(&s->job, false)) continue;
        s->rc = serve(s);
        atomic_store(&s->done, true);
        xSemaphoreGive(s->look);
        let_go(s);
    }
    atomic_store(&s->gone, true);
    vTaskSuspend(NULL);             /* sg_app_http_end() deletes it */
}

/* ---- the caller's side ---- */

static void slot_free(slot_t *s)
{
    if (!s) return;
    if (s->go) vSemaphoreDelete(s->go);
    if (s->look) vSemaphoreDelete(s->look);
    if (s->buf) heap_caps_free(s->buf);
    heap_caps_free(s);
}

static slot_t *slot_make(void)
{
    slot_t *s = heap_caps_calloc(1, sizeof(*s), MALLOC_CAP_SPIRAM);
    if (!s) return NULL;
    s->buf = heap_caps_malloc(SG_APP_HTTP_PIECE, MALLOC_CAP_SPIRAM);
    s->go = xSemaphoreCreateBinary();
    s->look = xSemaphoreCreateBinary();
    atomic_store(&s->held, 2);
    if (!s->buf || !s->go || !s->look ||
        xTaskCreatePinnedToCoreWithCaps(slot_task, "app_http", STACK, s, PRIO, &s->task, 0, MALLOC_CAP_SPIRAM) != pdPASS) {
        slot_free(s);
        return NULL;
    }
    return s;
}

/* a free slot, held for both; the first time it is made. One App has one
 * worker, so two callers at once are two Apps. */
static slot_t *slot_take(int *why)
{
    *why = SG_APP_HTTP_E_BUSY;
    for (int i = 0; i < SLOTS; i++) {
        portENTER_CRITICAL(&s_mux);
        slot_t *s = s_slot[i];
        bool got = s && atomic_exchange(&s->free, false);
        if (got) atomic_store(&s->held, 2);
        portEXIT_CRITICAL(&s_mux);
        if (got) return s;
        if (s) continue;
        s = slot_make();
        if (!s) {
            *why = SG_APP_HTTP_E_NO_MEMORY;
            return NULL;
        }
        portENTER_CRITICAL(&s_mux);
        got = !s_slot[i];
        if (got) s_slot[i] = s;
        portEXIT_CRITICAL(&s_mux);
        if (got) return s;
        vTaskDeleteWithCaps(s->task);       /* another one was faster */
        slot_free(s);
    }
    return NULL;
}

static bool told(const sg_app_http_req_t *r)
{
    return r->stop && r->stop(r->stop_ctx);
}

/* the caller waits for the task and gives it the pieces */
static int attend(const sg_app_http_req_t *r, slot_t *s)
{
    size_t off = 0;
    while (!atomic_load(&s->done)) {
        if (told(r)) return SG_APP_HTTP_E_STOPPED;
        if (atomic_exchange(&s->want, false)) {
            size_t n = r->len - off < SG_APP_HTTP_PIECE ? r->len - off : SG_APP_HTTP_PIECE;
            if (r->body(r->ctx, off, s->buf, n) != 0 || told(r)) return SG_APP_HTTP_E_STOPPED;
            off += n;
            s->piece_n = n;
            atomic_store(&s->piece, true);
            xSemaphoreGive(s->go);
            continue;
        }
        xSemaphoreTake(s->look, pdMS_TO_TICKS(SG_APP_HTTP_STOP_MS));
    }
    if (told(r)) return SG_APP_HTTP_E_STOPPED;
    if (s->rc == SG_APP_HTTP_OK) {
        if (s->h.len) memcpy(r->resp, s->ans, s->h.len);
        *r->resp_len = s->h.len;
        *r->status = s->h.status;
    }
    return s->rc;
}

int sg_app_http(const sg_app_http_req_t *r)
{
    if (!r || !r->app_id || !r->onion || !r->port || (r->len && !r->body) || !r->resp_len || !r->status ||
        (r->resp_cap && !r->resp) || r->resp_cap > SG_APP_HTTP_RESP_MAX)
        return SG_APP_HTTP_E_ARG;
    *r->resp_len = 0;
    if (simplego_core_transport_mode() != SG_TRANSPORT_TOR_STRICT) return SG_APP_HTTP_E_DIRECT;
    if (atomic_load(&s_quit) || told(r)) return SG_APP_HTTP_E_STOPPED;
    int why;
    slot_t *s = slot_take(&why);
    if (!s) return why;

    sg_onion_name(r->onion, s->host);
    s->head_n = sg_http1_request(s->head, r->method, s->host, r->path, r->len);
    s->ans_cap = r->resp_cap;
    s->ans = heap_caps_malloc(s->ans_cap ? s->ans_cap : 1, MALLOC_CAP_SPIRAM);
    if (s->head_n < 0 || !s->ans) {
        int rc = s->ans ? SG_APP_HTTP_E_ARG : SG_APP_HTTP_E_NO_MEMORY;
        let_go(s);
        let_go(s);                  /* the task never heard of it */
        return rc;
    }
    /* who these streams are: no relay's identity and no other App's */
    static const char what[] = "simplego app stream v1";
    uint8_t in[sizeof(what) + 64 + 32] = { 0 }, id[SG_SHA256_LEN];
    memcpy(in, what, sizeof(what));
    strncpy((char *)in + sizeof(what), r->app_id, 64);
    memcpy(in + sizeof(what) + 64, r->onion, 32);
    sg_sha256(in, sizeof(in), id);
    sg_stream_isolation_init(&s->iso, id, SG_PURPOSE_PROBE, -1, 0);
    s->port = r->port;
    s->len = r->len;
    uint32_t ms = r->timeout_ms && r->timeout_ms < SG_APP_HTTP_TIME_MAX_MS ? r->timeout_ms : SG_APP_HTTP_TIME_MAX_MS;
    s->until_us = esp_timer_get_time() + (int64_t)ms * 1000;
    atomic_store(&s->stop, false);
    atomic_store(&s->want, false);
    atomic_store(&s->piece, false);
    atomic_store(&s->done, false);
    atomic_store(&s->job, true);
    xSemaphoreGive(s->go);

    int rc = attend(r, s);
    if (rc == SG_APP_HTTP_E_STOPPED) {
        atomic_store(&s->stop, true);
        xSemaphoreGive(s->go);
    }
    let_go(s);
    return rc;
}

bool sg_app_http_end(uint32_t timeout_ms)
{
    int64_t until = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    atomic_store(&s_quit, true);
    for (int i = 0; i < SLOTS; i++) {
        slot_t *s = s_slot[i];
        if (!s) continue;
        while (!atomic_load(&s->gone) || !atomic_load(&s->free)) {
            if (esp_timer_get_time() >= until) {
                ESP_LOGE(TAG, "a request did not end");
                return false;
            }
            xSemaphoreGive(s->go);
            vTaskDelay(pdMS_TO_TICKS(5));
        }
        vTaskDeleteWithCaps(s->task);
        s_slot[i] = NULL;
        slot_free(s);
    }
    atomic_store(&s_quit, false);
    return true;
}
