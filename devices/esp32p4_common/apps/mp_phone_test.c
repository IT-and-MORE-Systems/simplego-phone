/**
 * SimpleGo - mp_phone_test.c
 * Test builds only (Apps 19): Moneypenny driven and watched from the serial
 * console. No text, code, key or address is printed.
 *
 *   mp                   page, calls so far, what waits
 *   mp at ACT ARG        where the page's own button ACT ARG is (mp_view.h)
 *   mp at field N        where its text field N is
 *   mp clip TEXT         a text into the clipboard, '|' for a new line
 *   mp clock MS          added to the App's clock (0: none)
 *   mp cut store|http|any N [after]
 *                        the chip resets at the N-th such call from now on,
 *                        before it is done or right after it
 *   mp cut off
 *   mp film on [ring] | off     every frame of the App's page that differs from the
 *                        one before, as a hash, on a clock of its own: a wait
 *                        for the server takes the same time in every film
 *   mp film              the film's frames
 *   aes                  the known answers of the hardware AES
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "mp_phone_test.h"

#if MP_PHONE_TEST

#include "mp_ui.h"
#include "p4_app_aes.h"
#include "../ui/ui_nav.h"
#include "src/display/lv_display_private.h"
#include "../ui/widgets/ui_clip.h"
#include "../ui/widgets/ui_note.h"
#include "../ui/screens/ui_app_page.h"

#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "sodium.h"

static const char *TAG = "MP_TEST";

/* ---- a reset at one of the worker's calls ---- */

static atomic_uint s_calls[2], s_idle, s_answered;    /* answered: requests that came back */
static atomic_int s_cut;                /* calls to go; 0: none */
static int s_cut_what;                  /* mpt_call_t, 2: any */
static bool s_cut_after;
static atomic_llong s_clock;

void mp_phone_test_call(mpt_call_t what, bool before)
{
    if (before) atomic_fetch_add(&s_calls[what], 1);
    else if (what == MPT_HTTP) atomic_fetch_add(&s_answered, 1);
    if (atomic_load(&s_cut) <= 0 || (s_cut_what != 2 && s_cut_what != (int)what) || before == s_cut_after) return;
    if (atomic_fetch_sub(&s_cut, 1) != 1) return;
    esp_rom_printf("\nMPT: reset at a call (%s, %s)\n", what == MPT_STORE ? "store" : "http", before ? "before" : "after");
    esp_rom_software_reset_system();
}

void mp_phone_test_idle(void) { atomic_fetch_add(&s_idle, 1); }
int64_t mp_phone_test_clock(void) { return atomic_load(&s_clock); }

/* ---- the film ---- */

#define FILM_MAX    4000
#define STEP_MS     16
#define REAL_MS     30                  /* a step takes at least this long, or Tor gets no time beside it */
#define WAIT_STEPS  30                 /* the page that waits for the server moves this long, then it stands until the answer is there */

typedef struct { uint32_t t, hash; uint8_t page; } frame_t;
static struct {
    frame_t *f;
    int n;
    bool on, full, ring, drawn;       /* drawn: a frame since the last step */
    uint32_t t, wait_n, idle_at, answered_at;
    bool back;                  /* the answer is there */
    lv_timer_t *timer;
} F;

static uint32_t film_tick(void) { return F.t; }

/* LVGL's clock: a step for each time its timers are looked at */
static void film_step(lv_timer_t *t)
{
    (void)t;
    static int64_t last;
    int64_t now = esp_timer_get_time();
    if (now - last < REAL_MS * 1000) return;
    last = now;
    /* what changed is drawn first, so that every step has its frame in every film */
    if (lv_display_get_default()->inv_p && !F.drawn) {
        lv_timer_ready(lv_display_get_refr_timer(lv_display_get_default()));
        return;
    }
    F.drawn = false;
    if (mp_ui_page() != MP_PAGE_SENDING) F.wait_n = 0;
    else if (++F.wait_n == 1) {
        F.answered_at = atomic_load(&s_answered), F.back = false;
        /* the App looks for the answer on a beat of its own: here it begins anew */
        for (lv_timer_t *x = lv_timer_get_next(NULL); x; x = lv_timer_get_next(x)) lv_timer_reset(x);
    }
    else if (F.wait_n > WAIT_STEPS) {
        /* stands still until the answer is there and the worker has nothing more to do */
        if (!F.back && atomic_load(&s_answered) != F.answered_at) F.back = true, F.idle_at = atomic_load(&s_idle);
        if (!F.back || atomic_load(&s_idle) - F.idle_at < 3) {
            F.wait_n = WAIT_STEPS;
            return;
        }
        if (F.wait_n > 2 * WAIT_STEPS) F.wait_n = WAIT_STEPS + 1;
    }
    F.t += STEP_MS;
}

/* dial: without the ring of the main page, which shows how much of the time
 * since the last check-in is over and so is another one in every film */
static uint32_t hash_area(const uint8_t *p, uint32_t stride, bool dial)
{
    uint32_t h = 2166136261u;
    for (int y = 0; y < 708; y++, p += stride) {
        const uint32_t *w = (const uint32_t *)p;
        bool ring = dial && y >= 84 && y < 352;
        for (int i = 0; i < 360; i++) {
            if (ring && i == 75) i = 286;
            h = (h ^ w[i]) * 16777619u, h ^= h >> 15;
        }
    }
    return h;
}

static void film_frame(lv_event_t *e)
{
    F.drawn = true;
    if (!F.on || F.full) return;
    lv_draw_buf_t *fb = lv_display_get_buf_active(lv_event_get_target(e));
    if (!fb) return;
    ui_nav_ppa_wait();
    uint32_t h = hash_area(fb->data, fb->header.stride, F.ring);
    if (F.n && F.f[F.n - 1].hash == h) return;
    if (F.n == FILM_MAX) {
        F.full = true;
        return;
    }
    F.f[F.n++] = (frame_t){ F.t, h, (uint8_t)mp_ui_page() };
}

static void film(bool on)
{
    lvgl_port_lock(0);
    static bool hooked;
    if (!hooked) lv_display_add_event_cb(lv_display_get_default(), film_frame, LV_EVENT_RENDER_READY, NULL);
    hooked = true;
    if (!F.f) F.f = heap_caps_malloc(FILM_MAX * sizeof(*F.f), MALLOC_CAP_SPIRAM);
    if (on && F.f && !F.on) {
        F.n = 0, F.full = false, F.wait_n = 0;
        F.t = lv_tick_get();
        F.timer = lv_timer_create(film_step, 0, NULL);
        lv_tick_set_cb(film_tick);
        F.on = true;
        lv_obj_invalidate(lv_screen_active());
    } else if (!on && F.on) {
        F.on = false;
        lv_timer_delete(F.timer);
        lv_tick_set_cb(NULL);
        for (lv_timer_t *t = lv_timer_get_next(NULL); t; t = lv_timer_get_next(t)) lv_timer_reset(t);
    }
    lvgl_port_unlock();
    ESP_LOGI(TAG, "film: %s, %d frames%s", F.on ? "on" : "off", F.n, F.full ? ", FULL" : "");
}

static void film_print(void)
{
    for (int i = 0; F.f && i < F.n; i += 6) {
        char l[160];
        int o = 0;
        for (int k = i; k < i + 6 && k < F.n; k++)
            o += snprintf(l + o, sizeof(l) - (size_t)o, " %u:%lu:%08lx", F.f[k].page, (unsigned long)(F.f[k].t - F.f[0].t), (unsigned long)F.f[k].hash);
        ESP_LOGI(TAG, "FILM%s", l);
        if (i % 60 == 0) vTaskDelay(pdMS_TO_TICKS(20));
    }
    ESP_LOGI(TAG, "FILM end, %d frames", F.n);
}

/* ---- where a button is ---- */

static void where(lv_obj_t *o)
{
    lv_area_t a;
    if (o) lv_obj_update_layout(o), lv_obj_get_coords(o, &a);
    if (o) ESP_LOGI(TAG, "at %ld %ld, %ld x %ld", (long)(a.x1 + a.x2) / 2, (long)(a.y1 + a.y2) / 2, (long)lv_area_get_width(&a), (long)lv_area_get_height(&a));
    else ESP_LOGI(TAG, "at: not on this page (page %d)", mp_ui_page());
}

bool mp_phone_test_line(const char *line)
{
    int a = 0, b = 0;
    long long ms = 0;
    char w[8] = "", x[8] = "";
    if (strcmp(line, "aes") == 0) {
        p4_app_aes_check();
    } else if (strcmp(line, "mp") == 0) {
        lvgl_port_lock(0);
        bool shown = ui_app_page_shown("simplego.moneypenny");
        int page = shown ? (int)mp_ui_page() : -1;
        bool note = ui_note_shown(), waits = ui_note_waiting();
        lvgl_port_unlock();
        ESP_LOGI(TAG, "page %d, stores %u, requests %u, idle %u, note %d, waiting %d", page, atomic_load(&s_calls[0]), atomic_load(&s_calls[1]),
                 atomic_load(&s_idle), note, waits);
    } else if (sscanf(line, "mp at field %d", &a) == 1) {
        lvgl_port_lock(0);
        where(ui_app_page_shown("simplego.moneypenny") && a >= 0 && a < MP_FIELD_COUNT ? mp_ui_field((mp_field_t)a) : NULL);
        lvgl_port_unlock();
    } else if (sscanf(line, "mp at %d %d", &a, &b) == 2) {
        lvgl_port_lock(0);
        where(ui_app_page_shown("simplego.moneypenny") ? mp_ui_touch((mp_act_t)a, b) : NULL);
        lvgl_port_unlock();
    } else if (strncmp(line, "mp clip ", 8) == 0) {
        char t[300];
        snprintf(t, sizeof(t), "%s", line + 8);
        for (char *c = t; *c; c++) if (*c == '|') *c = '\n';
        lvgl_port_lock(0);
        bool ok = ui_clip_set(t);
        lvgl_port_unlock();
        sodium_memzero(t, sizeof(t));
        ESP_LOGI(TAG, "clip: %s", ok ? "set" : "failed");
    } else if (sscanf(line, "mp clock %lld", &ms) == 1) {
        atomic_store(&s_clock, ms);
        ESP_LOGI(TAG, "clock: %lld ms", ms);
    } else if (strcmp(line, "mp cut off") == 0) {
        atomic_store(&s_cut, 0);
        ESP_LOGI(TAG, "cut: off");
    } else if (sscanf(line, "mp cut %7s %d %7s", w, &a, x) >= 2 && a > 0) {
        s_cut_what = w[0] == 's' ? MPT_STORE : w[0] == 'h' ? MPT_HTTP : 2;
        s_cut_after = x[0] == 'a';
        atomic_store(&s_cut, a);
        ESP_LOGI(TAG, "cut: at call %d, %s", a, s_cut_after ? "after it" : "before it");
    } else if (strcmp(line, "mp film on") == 0 || strcmp(line, "mp film on ring") == 0) {
        F.ring = line[10] != 0;
        film(true);
    } else if (strcmp(line, "mp film off") == 0) {
        film(false);
    } else if (strcmp(line, "mp film") == 0) {
        film_print();
    } else {
        return false;
    }
    return true;
}

#else

bool mp_phone_test_line(const char *line)
{
    (void)line;
    return false;
}

#endif
