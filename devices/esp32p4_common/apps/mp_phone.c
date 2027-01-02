/**
 * SimpleGo - mp_phone.c
 * Apps 19: what Moneypenny gets from this Phone (its mp_phone.h and
 * mp_host.h): requests to its server over Tor, sealed records, the Vault's
 * files, the clock, notes, and a worker task of its own.
 *
 * One opening of a profile is one number; the App's calls carry it. From the
 * first moment of a lock on, no call of the worker's half does anything any
 * more, and the request that runs gives the worker its task back within
 * 20 ms (sg_app_http.h). What the worker may still be in is a write to the
 * card or a read from it: such a one is finished. mp_phone_quiet() waits for
 * that before the core takes its memory down.
 *
 * Nothing of what passes here is logged: no address, no path, no name of a
 * record, no text.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "mp_phone_fw.h"

#if CONFIG_SIMPLEGO_APP_MONEYPENNY

#include "mp_phone.h"
#include "mp_host_text.h"
#include "mp_phone_test.h"
#include "p4_app_aes.h"
#include "p4_apps.h"
#include "../app/p4_tor.h"
#include "../ui/ui_apps.h"
#include "../ui/ui_main.h"
#include "../ui/ui_strings.h"
#include "../ui/screens/ui_app_page.h"
#include "../ui/screens/ui_msg_menu.h"
#include "../ui/screens/ui_screens.h"
#include "../ui/theme/ui_theme.h"
#include "../ui/widgets/ui_clip.h"
#include "../ui/widgets/ui_note.h"

#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "esp_timer.h"
#include "sodium.h"

#include "sg_app_files.h"
#include "sg_app_http.h"
#include "sg_app_store.h"
#include "sg_apphost.h"
#include "sg_entropy.h"
#include "sg_transport.h"

static const char *TAG = "MP_PHONE";

#define APP_ID          "simplego.moneypenny"
#define SERVER_PORT     80
#define WORK_STACK      12288           /* PSRAM: whatever writes the flash does it on a task of its own */
#define WORK_PRIO       3
#define WORK_SLEEP_MS   50
#define TICK_MS         200

/* ======================================================================
 * one opening of a profile
 * ====================================================================*/

static atomic_uint s_gen;               /* the opening's number; 0: none yet */
static atomic_bool s_open;
static mp_host s_host;

static struct {
    TaskHandle_t task;
    bool (*step)(void *app);
    void (*tick)(void *app);
    void *app;
    atomic_bool stop, gone;
    lv_timer_t *timer;
} W;
static atomic_bool s_asks, s_hurry;     /* a request runs; a person waits for another one */

static bool alive(void *user)
{
    return atomic_load(&s_open) && (unsigned)(uintptr_t)user == atomic_load(&s_gen) &&
           !(W.task && xTaskGetCurrentTaskHandle() == W.task && atomic_load(&W.stop));
}

static bool dead(void *user) { return !alive(user); }

/* ======================================================================
 * the server
 * ====================================================================*/

/* Record "mp.server". The ticket's one-time Tor key and the device's own one
 * wait here for a call of the Tor transport that takes a client's key
 * (rend-spec-v3, client authorization): the archive 0.175.0 has none, asked
 * for in comm-066. With it, use_ticket() hands on the key made from seed
 * (mp_ticket_tor_key), and after the pairing the device's own. Until then the
 * server's onion service has to be open to everybody who knows its address,
 * and that is a lab state. */
typedef struct {
    uint8_t version;
    uint8_t onion[32];
    uint8_t seed[16];                   /* of the one-time key */
    uint8_t own_sk[32], own_pk[32];     /* X25519, made here, never leaves */
} server_t;
#define SERVER_REC "mp.server"

static server_t *s_srv;                 /* PSRAM; version 0: none known */
static bool s_srv_read;

static bool server_get(void)
{
    if (!s_srv) s_srv = heap_caps_calloc(1, sizeof(*s_srv), MALLOC_CAP_SPIRAM);
    if (!s_srv) return false;
    if (!s_srv_read) {
        size_t n = 0;
        int rc = sg_app_store_load(APP_ID, SERVER_REC, (uint8_t *)s_srv, sizeof(*s_srv), &n);
        if (rc == SG_APP_STORE_NONE || (rc == SG_APP_STORE_OK && n != sizeof(*s_srv))) sodium_memzero(s_srv, sizeof(*s_srv));
        else if (rc != SG_APP_STORE_OK) return false;
        s_srv_read = true;
    }
    return s_srv->version == 1;
}

static void server_forget(void)
{
    if (s_srv) sodium_memzero(s_srv, sizeof(*s_srv));
    s_srv_read = false;
}

static int h_use_ticket(void *user, const mp_ticket *t)
{
    if (!alive(user) || t->kind != MP_TICKET_ONION || sodium_is_zero(t->address, 32)) return -1;
    bool have = server_get();
    if (!s_srv || !s_srv_read) return -1;       /* not readable now: nothing is written over it */
    server_t n = { .version = 1 };
    memcpy(n.onion, t->address, 32);
    memcpy(n.seed, t->seed, 16);
    if (have) {
        memcpy(n.own_sk, s_srv->own_sk, 32);
        memcpy(n.own_pk, s_srv->own_pk, 32);
    } else {
        crypto_box_keypair(n.own_pk, n.own_sk);
    }
    int rc = sg_app_store_save(APP_ID, SERVER_REC, (const uint8_t *)&n, sizeof(n), SG_APP_STORE_SMALL);
    if (rc == SG_APP_STORE_OK) *s_srv = n;
    sodium_memzero(&n, sizeof(n));
    return rc == SG_APP_STORE_OK ? 0 : -1;
}

/* where this phone's server is; the App compares it with a ticket's. A ticket
 * that lets another device in needs a key of its own (above): not yet. */
static int h_make_ticket(void *user, mp_ticket *t)
{
    if (!alive(user) || !server_get()) return -1;
    t->kind = MP_TICKET_ONION;
    memcpy(t->address, s_srv->onion, 32);
    return 0;
}

typedef struct { void *user; } stop_t;
static bool http_stop(void *ctx)
{
    return dead(((stop_t *)ctx)->user) || atomic_load(&s_hurry);
}

static int h_http(void *user, const char *method, const char *path, int (*body)(void *, size_t, uint8_t *, size_t), void *ctx,
                  size_t len, uint8_t *resp, size_t resp_cap, size_t *resp_len, int *status)
{
    size_t none = 0;
    if (!alive(user) || !server_get()) return -1;
    stop_t st = { user };
    sg_app_http_req_t r = { .app_id = APP_ID, .onion = s_srv->onion, .port = SERVER_PORT, .method = method, .path = path,
                            .body = body, .ctx = ctx, .len = len, .resp = resp, .resp_cap = resp_cap,
                            /* a check-in or a question is answered at once: a server that says nothing holds
                             * up the next one for two minutes, not for five */
                            .timeout_ms = len <= 512 ? 120000 : 0,
                            .resp_len = resp_len ? resp_len : &none, .status = status, .stop = http_stop, .stop_ctx = &st };
    atomic_store(&s_hurry, false);              /* it was for the request before this one */
    atomic_store(&s_asks, true);
    int64_t t0 = esp_timer_get_time();
    mp_phone_test_call(MPT_HTTP, true);
    int rc = sg_app_http(&r);
    mp_phone_test_call(MPT_HTTP, false);
    atomic_store(&s_asks, false);
    // log-ok: a fixed word and a time
    if (rc != SG_APP_HTTP_E_DIRECT) ESP_LOGI(TAG, "a request to the server: %s after %lld ms", sg_app_http_err_name(rc),
                                             (long long)((esp_timer_get_time() - t0) / 1000));
    return rc == SG_APP_HTTP_OK && alive(user) ? 0 : -1;
}

static void h_hurry(void *user)
{
    (void)user;
    if (atomic_load(&s_asks)) atomic_store(&s_hurry, true);
}

/* ======================================================================
 * storage, files, crypto
 * ====================================================================*/

static int h_load(void *user, const char *name, uint8_t *buf, size_t cap, size_t *len)
{
    if (!alive(user)) return -1;
    return sg_app_store_load(APP_ID, name, buf, cap, len);      /* 0, 1 and 2 as in mp_host.h */
}

static int h_store(void *user, const char *name, const uint8_t *buf, size_t len)
{
    if (!alive(user)) return -1;
    bool keys = strcmp(name, "mp.device") == 0;     /* without them nothing can be stopped: in the NVS, twice */
    mp_phone_test_call(MPT_STORE, true);
    int rc = sg_app_store_save(APP_ID, name, buf, len, keys ? SG_APP_STORE_SMALL : SG_APP_STORE_LARGE);
    mp_phone_test_call(MPT_STORE, false);
    return rc == SG_APP_STORE_OK ? 0 : -1;
}

static int h_file_size(void *user, uint32_t id, bool strip, uint32_t *size)
{
    uint64_t n = 0;
    if (!alive(user) || !ui_app_active(UI_APP_VAULT)) return -1;
    int rc = sg_app_file_size(id, strip, &n, dead, user);
    if (rc == SG_APP_FILE_OK && n > UINT32_MAX) rc = SG_APP_FILE_GONE;
    *size = (uint32_t)n;
    return rc;
}

static int h_file_read(void *user, uint32_t id, bool strip, uint32_t off, uint8_t *buf, size_t n)
{
    if (!alive(user) || !ui_app_active(UI_APP_VAULT)) return -1;
    return sg_app_file_read(id, strip, off, buf, n, dead, user);
}

static int h_aes_gcm(void *user, const uint8_t key[32], const uint8_t nonce[12], const uint8_t *aad, size_t aad_len,
                     uint8_t *buf, size_t n, uint8_t tag[16])
{
    return alive(user) ? p4_app_aes256gcm(key, nonce, aad, aad_len, buf, n, tag) : -1;
}

static int h_identity(void *user, uint8_t pk[32]) { return alive(user) ? sg_app_identity(pk) : -1; }
static int h_identity_sign(void *user, const uint8_t *m, size_t n, uint8_t sig[64])
{
    return alive(user) ? sg_app_identity_sign(m, n, sig) : -1;
}

static void h_random(void *user, uint8_t *buf, size_t n)
{
    (void)user;
    if (sg_entropy_fill(buf, n) != SG_ENTROPY_OK) sg_entropy_fatal("an App's random bytes");
}

static void *h_mem_get(void *user, size_t n) { (void)user; return heap_caps_calloc(1, n, MALLOC_CAP_SPIRAM); }
static void h_mem_put(void *user, void *p, size_t n) { (void)user, (void)n; heap_caps_free(p); }

/* ======================================================================
 * the clock
 * ====================================================================*/

static int64_t h_now_ms(void *user)
{
    (void)user;
    struct timeval t;
    gettimeofday(&t, NULL);
    return (int64_t)t.tv_sec * 1000 + t.tv_usec / 1000 + mp_phone_test_clock();
}

static void h_to_local(void *user, int64_t ms, mp_local_t *out)
{
    (void)user;
    time_t s = (time_t)(ms / 1000);
    struct tm t;
    localtime_r(&s, &t);
    *out = (mp_local_t){ t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min };
}

static int64_t h_from_local(void *user, const mp_local_t *l)
{
    (void)user;
    struct tm t = { .tm_year = l->year - 1900, .tm_mon = l->month - 1, .tm_mday = l->day, .tm_hour = l->hour,
                    .tm_min = l->minute, .tm_isdst = -1 };
    return (int64_t)mktime(&t) * 1000;
}

static const char *h_zone(void *user) { (void)user; return ui_tz_name(); }

/* ======================================================================
 * the UI task's half
 * ====================================================================*/

static void h_hold_lock(void *user, bool on) { (void)user; ui_autolock_hold(UI_HOLD_BY_SERVICE, on); }

static int h_vault_list(void *user, mp_vault_file_t *out, int cap)
{
    if (!alive(user) || cap <= 0 || !ui_app_active(UI_APP_VAULT)) return 0;     /* a Vault that is hidden stays hidden */
    sg_app_file_t *f = heap_caps_malloc((size_t)cap * sizeof(*f), MALLOC_CAP_SPIRAM);
    int k = f ? sg_app_files_list(f, cap) : 0, n = 0;
    for (int i = 0; i < k; i++) {
        if (f[i].size > UINT32_MAX) continue;
        out[n] = (mp_vault_file_t){ .id = f[i].id, .size = (uint32_t)f[i].size, .place_time = f[i].details };
        _Static_assert(sizeof(out[n].name) >= sizeof(f[i].name), "a Vault name fits the App's");
        memcpy(out[n++].name, f[i].name, sizeof(f[i].name));
    }
    if (f) {
        sodium_memzero(f, (size_t)cap * sizeof(*f));
        heap_caps_free(f);
    }
    return n;
}

static bool h_tor_ready(void *user)
{
    (void)user;
    if (simplego_core_transport_mode() != SG_TRANSPORT_TOR_STRICT) return false;
    const sg_transport_t *t = simplego_core_transport();
    sg_transport_status_t st = { 0 };
    if (t) t->status(&st);
    return st.state == SG_TRANSPORT_STATE_READY;
}

/* not "starting": the Phone is direct, or its start was cancelled, and stays so until the user changes it */
static bool h_tor_off(void *user)
{
    (void)user;
    return simplego_core_transport_mode() != SG_TRANSPORT_TOR_STRICT || p4_tor_offline();
}

/* a start that was cancelled goes on here; the Tor App has no button for it */
static void tor_app_async(void *arg)
{
    (void)arg;
    if (p4_tor_offline()) ui_torstart_restart();
    else ui_apps_show(UI_APP_TOR);
}
static void h_open_tor_app(void *user) { (void)user; lv_async_call(tor_app_async, NULL); }

/* "2 hours", "30 minutes" */
static void span(int minutes, char *out, size_t cap)
{
    mp_lang_t l = mp_phone_lang();
    bool h = minutes >= 60 && minutes % 60 == 0;
    int n = h ? minutes / 60 : minutes;
    snprintf(out, cap, mp_host_text(l, h ? n == 1 ? "mp_t_hour" : "mp_t_hours" : n == 1 ? "mp_t_minute" : "mp_t_minutes"), n);
}

static void h_notify(void *user, mp_note_t note, int minutes)
{
    static const char *const key[] = {
        [MP_NOTE_DEADLINE] = "mp_n_deadline", [MP_NOTE_GRACE] = "mp_n_grace", [MP_NOTE_SERVER_AWAY] = "mp_n_away",
        [MP_NOTE_SERVER_BACK] = "mp_n_back", [MP_NOTE_NEWS] = "mp_n_news", [MP_NOTE_RESTORED] = "mp_n_restored",
        [MP_NOTE_NEW_PLAN] = "mp_n_new_plan", [MP_NOTE_BAD_PLAN] = "mp_n_bad_plan", [MP_NOTE_NO_TIME] = "mp_n_no_time",
    };
    if (!alive(user) || (size_t)note >= sizeof(key) / sizeof(key[0])) return;
    bool counts = note == MP_NOTE_DEADLINE || note == MP_NOTE_GRACE;
    /* who has the App before them reads it there; a deadline is said all the same */
    if (!counts && ui_lock_is_open() && ui_app_page_shown(APP_ID)) return;
    char s[32] = "", t[160];
    const char *w = mp_host_text(mp_phone_lang(), key[note]);
    if (counts) span(minutes, s, sizeof(s));
    snprintf(t, sizeof(t), w ? w : "", s);
    ui_note_app(APP_ID, mp_host_text(mp_phone_lang(), "mp_name"), ui_apps_icon(APP_ID), t, counts);
}

static void h_send_in_chat(void *user, const char *text) { (void)user; ui_forward_own(text); }

static void h_copy(void *user, const char *text)
{
    (void)user;
    if (ui_clip_set(text)) ui_toast(ui_str(S_COPIED));
}

/* ======================================================================
 * mp_phone.h
 * ====================================================================*/

static const mp_host k_host = {
    .http = h_http, .use_ticket = h_use_ticket, .make_ticket = h_make_ticket, .file_size = h_file_size,
    .file_read = h_file_read, .aes_gcm = h_aes_gcm, .identity = h_identity, .identity_sign = h_identity_sign,
    /* try_mail and try_sms: this host cannot test an account, so the App does not offer it */
    .no_tickets = true,             /* the way to the server has no client authorization yet: nobody else can be let in */
    .load = h_load, .store = h_store, .now_ms = h_now_ms, .random = h_random, .mem_get = h_mem_get, .mem_put = h_mem_put,
    .hurry = h_hurry, .hold_lock = h_hold_lock, .to_local = h_to_local, .from_local = h_from_local, .zone = h_zone,
    .vault_list = h_vault_list, .tor_ready = h_tor_ready, .tor_off = h_tor_off, .open_tor_app = h_open_tor_app, .show = mp_phone_show,
    .close = mp_phone_close, .notify = h_notify, .send_in_chat = h_send_in_chat, .copy = h_copy,
};

const mp_host *mp_phone_host(void)
{
    return atomic_load(&s_open) ? &s_host : NULL;
}

mp_lang_t mp_phone_lang(void)
{
    return ui_lang() == UI_LANG_DE ? MP_LANG_DE : MP_LANG_EN;
}

void *mp_phone_psram(size_t n) { return heap_caps_calloc(1, n, MALLOC_CAP_SPIRAM); }
void mp_phone_psram_free(void *p, size_t n) { (void)n; heap_caps_free(p); }

/* wakes the worker; a semaphore and not its task, which may be gone by then */
static SemaphoreHandle_t s_wake;
static StaticSemaphore_t s_wake_buf;

static void work_task(void *arg)
{
    (void)arg;
    while (!atomic_load(&W.stop)) {
        if (W.step(W.app)) continue;
        mp_phone_test_idle();
        xSemaphoreTake(s_wake, pdMS_TO_TICKS(WORK_SLEEP_MS));
    }
    sg_app_file_close();                /* the Vault file it was reading */
    atomic_store(&W.gone, true);
    vTaskSuspend(NULL);                 /* task_free() deletes it */
}

static void tick_cb(lv_timer_t *t)
{
    (void)t;
    if (W.tick && !atomic_load(&W.stop)) W.tick(W.app);
}

/* W's task and its end: an App step (Switch off, Remove) and a lock can stop
 * the worker at the same moment. Held for a look only, never while waiting. */
static portMUX_TYPE s_w_mux = portMUX_INITIALIZER_UNLOCKED;

/* the worker is out: whoever sees it first takes it away. True: none is left. */
static bool task_done(void)
{
    portENTER_CRITICAL(&s_w_mux);
    TaskHandle_t t = W.task;
    bool mine = t && atomic_load(&W.gone);
    if (mine) W.task = NULL, W.step = NULL, W.tick = NULL, W.app = NULL;
    portEXIT_CRITICAL(&s_w_mux);
    if (mine) vTaskDeleteWithCaps(t);
    return mine || !t;
}

sg_app_err_t mp_phone_worker_start(bool (*step)(void *app), void (*tick)(void *app), void *app)
{
    if (!task_done()) return SG_APP_E_BUSY;
    if (!s_wake) s_wake = xSemaphoreCreateBinaryStatic(&s_wake_buf);
    atomic_store(&W.stop, false);
    atomic_store(&W.gone, false);
    W.step = step;
    W.tick = tick;
    W.app = app;
    mp_phone_ui_lock();
    W.timer = lv_timer_create(tick_cb, TICK_MS, NULL);
    mp_phone_ui_unlock();
    if (W.timer && xTaskCreatePinnedToCoreWithCaps(work_task, "mp_work", WORK_STACK, NULL, WORK_PRIO, &W.task, 0,
                                                   MALLOC_CAP_SPIRAM) == pdPASS) return SG_APP_OK;
    mp_phone_ui_lock();
    if (W.timer) lv_timer_delete(W.timer);
    mp_phone_ui_unlock();
    memset(&W, 0, sizeof(W));
    ESP_LOGE(TAG, "no worker");
    return SG_APP_E_NO_MEMORY;
}

sg_app_err_t mp_phone_worker_stop(int ms)
{
    portENTER_CRITICAL(&s_w_mux);
    bool runs = W.task != NULL;
    if (runs) atomic_store(&W.stop, true);
    portEXIT_CRITICAL(&s_w_mux);
    if (!runs) return SG_APP_OK;
    mp_phone_ui_lock();
    if (W.timer) lv_timer_delete(W.timer);
    W.timer = NULL;
    mp_phone_ui_unlock();
    xSemaphoreGive(s_wake);
    for (int64_t until = esp_timer_get_time() + (int64_t)ms * 1000; !task_done();) {
        if (esp_timer_get_time() >= until) return SG_APP_E_STOP;
        vTaskDelay(1);
    }
    return SG_APP_OK;
}

/* LVGL's lock is recursive, on its own task too */
void mp_phone_ui_lock(void) { lvgl_port_lock(0); }
void mp_phone_ui_unlock(void) { lvgl_port_unlock(); }

sg_app_err_t mp_phone_wipe(void)
{
    server_forget();
    mp_phone_ui_lock();
    ui_note_wipe(APP_ID);
    mp_phone_ui_unlock();
    return sg_app_store_wipe(APP_ID) == SG_APP_STORE_OK ? SG_APP_OK : SG_APP_E_WIPE;
}

/* ======================================================================
 * the firmware's side (mp_phone_fw.h)
 * ====================================================================*/

void mp_phone_open(void)
{
    unsigned g = atomic_load(&s_gen) + 1;
    if (g == 0) g = 1;
    s_host = k_host;
    s_host.user = (void *)(uintptr_t)g;
    server_forget();
    atomic_store(&s_gen, g);
    atomic_store(&s_open, true);
}

void mp_phone_closing(void)
{
    atomic_store(&s_open, false);
}

bool mp_phone_quiet(uint32_t ms)
{
    atomic_store(&s_open, false);
    int64_t t0 = esp_timer_get_time();
    bool ok = mp_phone_worker_stop((int)ms) == SG_APP_OK;
    int64_t us = esp_timer_get_time() - t0;
    if (us > 50000 || !ok) ESP_LOGW(TAG, "lock: the worker %s, %lld ms", ok ? "was in a write or a read" : "did not end",
                                    (long long)(us / 1000));
    server_forget();
    return ok;
}

const char *mp_phone_text(const char *key)
{
    return mp_host_text(mp_phone_lang(), key);
}

#else

void mp_phone_open(void) {}
void mp_phone_closing(void) {}
bool mp_phone_quiet(uint32_t ms) { (void)ms; return true; }
const char *mp_phone_text(const char *key) { (void)key; return NULL; }

#endif
