/**
 * SimpleGo - ui_app_page.c
 * Apps 16: an App's own page (ui_app_page.h); Apps 18: the lamp with nothing
 * on it, the Dock out of the way (SDK 3)
 *
 * The signal's light is the backlight: the screen stays white and the
 * backlight switches it, so an edge is exact (an esp_timer at the time the
 * App's player scheduled it) and never tears. A frame would be shown at the
 * panel's next refresh, up to 16.6 ms late.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_app_page.h"
#include "ui_app_px.h"
#include "ui_screens.h"
#include "../ui_apps.h"
#include "../ui_dock.h"
#include "../ui_main.h"
#include "../ui_strings.h"
#include "../theme/ui_theme.h"
#include "../widgets/ui_bg.h"
#include "../widgets/ui_clip.h"
#include "../widgets/ui_go.h"
#include "../widgets/ui_keyboard.h"
#include "../widgets/ui_statusbar.h"
#include "p4_apps.h"
#include "p4_board.h"
#include "sg_apphost.h"
#include "sg_image.h"
#include "simplego_core.h"

#include <stdio.h>
#include <string.h>
#include <stdatomic.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static const char *TAG = "UI_APPPAGE";

#define C_WHITE     0xFFFFFF
#define KB_TICK_MS  100
/* the flash limit at the backlight itself, whatever the App asks: two
 * flashes begin at least this far apart, so never more than 3 in a second */
#define ONSET_MIN_US    400000
#define RETRY_POP_MS    100

typedef struct {
    const sg_app_desc_t *d;
    const sg_hook_page_ops_t *ops;
    void *hctx;
    void *state;                /* the App's; NULL: not open (any more) */
    sg_app_page_host_t host;
    lv_obj_t *app;              /* the App's parent */
    lv_obj_t *strip;            /* white under it while the screen is a lamp */
    lv_obj_t *cover;            /* SDK 3: the lamp over everything; clear while the Dock moves */
    lv_obj_t *kb, *kb_ta;
    lv_timer_t *tick;
    bool full, awake, wifi, bg;
    bool bare;                  /* full: with nothing on it (lamp) */
    bool every;                 /* every_frame() is on */
    int shift;                  /* the Dock is down by this */
    uint8_t light_pct;          /* the lamp's brightness */
    sg_app_page_why_t why;
} pg_t;

/* ======================================================================
 * the lamp
 * ====================================================================*/

static SemaphoreHandle_t s_light_mu;
static esp_timer_handle_t s_light_tm;
static struct {
    bool lamp;                  /* full screen: light() switches the backlight */
    bool on;                    /* what the backlight shows */
    uint8_t pct;
    bool pending, pending_on;
    int64_t pending_at;         /* us */
    int64_t last_on_us;         /* when the light last came on */
} s_li;

/* ---- test builds: every switch of the light ---- */

#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
#define SW_MAX 16384
typedef struct {
    int64_t at_us;              /* when the backlight switched */
    int32_t late_us;            /* after its scheduled time; -1: not scheduled */
    uint8_t on;
} sw_t;
static sw_t *s_sw;
static int s_sw_n;
static uint32_t s_sw_lost;

static void sw_note(bool on, int64_t at, int32_t late)
{
    if (!s_sw) return;
    if (s_sw_n >= SW_MAX) {
        s_sw_lost++;
        return;
    }
    s_sw[s_sw_n++] = (sw_t){ at, late, on };
}

static void sw_start(void)
{
    if (!s_sw) s_sw = heap_caps_malloc(sizeof(sw_t) * SW_MAX, MALLOC_CAP_SPIRAM);
    s_sw_n = 0;
    s_sw_lost = 0;
}

void ui_app_page_light_report(void)
{
    if (!s_sw || s_sw_n == 0) {
        ESP_LOGI(TAG, "LIGHT no switches");
        return;
    }
    int on_n = 0, late_n = 0, late_max = 0, win_max = 0;
    int64_t min_onset_gap = 0, last_onset = 0;
    for (int i = 0; i < s_sw_n; i++) {
        const sw_t *s = &s_sw[i];
        if (s->late_us >= 0) {
            late_n++;
            if (s->late_us > late_max) late_max = s->late_us;
        }
        if (!s->on) continue;
        on_n++;
        if (last_onset && (min_onset_gap == 0 || s->at_us - last_onset < min_onset_gap)) {
            min_onset_gap = s->at_us - last_onset;
        }
        last_onset = s->at_us;
        int w = 0;
        for (int k = i; k >= 0 && s->at_us - s_sw[k].at_us < 1000000; k--) w += s_sw[k].on;
        if (w > win_max) win_max = w;
    }
    ESP_LOGI(TAG, "LIGHT %d switches (%d on, %lu lost) over %lld ms: scheduled %d, latest %d us after its time; "
             "shortest gap between two flashes %lld us; most flashes in 1 s %d",
             s_sw_n, on_n, (unsigned long)s_sw_lost, (long long)((s_sw[s_sw_n - 1].at_us - s_sw[0].at_us) / 1000),
             late_n, late_max, (long long)min_onset_gap, win_max);
    /* the first switches as they were, for the lab to check against the code */
    for (int i = 0; i < s_sw_n && i < 24; i++) {
        ESP_LOGI(TAG, "LIGHT sw %d %d at %lld us, late %ld", i, s_sw[i].on,
                 (long long)(s_sw[i].at_us - s_sw[0].at_us), (long)s_sw[i].late_us);
    }
}
#else
static void sw_note(bool on, int64_t at, int32_t late)
{
    (void)on;
    (void)at;
    (void)late;
}

static void sw_start(void)
{
}

void ui_app_page_light_report(void)
{
}
#endif

/* under s_light_mu: the next switch at (us) */
static void arm(int64_t at, bool on)
{
    s_li.pending = true;
    s_li.pending_on = on;
    s_li.pending_at = at;
    int64_t in = at - esp_timer_get_time();
    esp_timer_start_once(s_light_tm, in > 0 ? (uint64_t)in : 1);
}

/* under s_light_mu */
static void apply(bool on, int32_t late_us)
{
    if (!s_li.lamp || on == s_li.on) return;
    int64_t now = esp_timer_get_time();
    if (on && s_li.last_on_us && now - s_li.last_on_us < ONSET_MIN_US) {
        esp_timer_stop(s_light_tm);
        arm(s_li.last_on_us + ONSET_MIN_US, true);   /* too soon: it waits */
        return;
    }
    s_li.on = on;
    if (on) s_li.last_on_us = now;
    p4_backlight_set(on ? s_li.pct : 0);
    sw_note(on, now, late_us);
}

static void light_cb(void *arg)
{
    (void)arg;
    xSemaphoreTake(s_light_mu, portMAX_DELAY);
    /* a callback that was already on its way when a later switch replaced the
     * armed one must not apply that one early */
    if (s_li.pending && esp_timer_get_time() >= s_li.pending_at - 200) {
        s_li.pending = false;
        int64_t late = esp_timer_get_time() - s_li.pending_at;
        apply(s_li.pending_on, late > 0 ? (int32_t)late : 0);
    }
    xSemaphoreGive(s_light_mu);
}

static bool light_init(void)
{
    if (s_light_tm) return true;
    s_light_mu = xSemaphoreCreateMutex();
    const esp_timer_create_args_t a = { .callback = light_cb, .name = "app_light" };
    return s_light_mu && esp_timer_create(&a, &s_light_tm) == ESP_OK;
}

/* under s_light_mu */
static void pending_drop(void)
{
    s_li.pending = false;
    esp_timer_stop(s_light_tm);         /* not running: nothing to do */
}

/* ======================================================================
 * the host's side (sg_app_page_host_t; ctx: the page)
 * ====================================================================*/

static ui_page_t *s_open;               /* the page whose App is open */

static pg_t *pg_of(void *ctx)
{
    ui_page_t *p = ctx;
    return p && p == s_open ? p->ctx : NULL;
}

static uint32_t h_now_ms(void *ctx)
{
    (void)ctx;
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static void close_async(void *arg)
{
    if (ui_nav_find(&ui_pg_app) == arg && ui_nav_top() == arg) ui_nav_pop();
}

static void h_close(void *ctx)
{
    if (pg_of(ctx)) lv_async_call(close_async, ctx);     /* not inside the App's own event */
}

static void kb_drop(pg_t *c)
{
    if (c->kb) lv_obj_delete(c->kb);
    c->kb = c->kb_ta = NULL;
}

static void kb_done(void *user)
{
    pg_t *c = pg_of(user);
    if (!c || !c->kb_ta) return;
    lv_obj_remove_state(c->kb_ta, LV_STATE_FOCUSED);
    lv_obj_send_event(c->kb_ta, LV_EVENT_DEFOCUSED, NULL);
    kb_drop(c);
}

/* the keys do not take the focus from the field they type into */
static void no_focus(lv_obj_t *o)
{
    lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICK_FOCUSABLE);
    for (uint32_t i = 0; i < lv_obj_get_child_count(o); i++) no_focus(lv_obj_get_child(o, (int32_t)i));
}

static void h_keyboard(void *ctx, struct _lv_obj_t *ta)
{
    pg_t *c = pg_of(ctx);
    if (!c) return;
    if (!ta) {
        kb_drop(c);
        return;
    }
    if (c->kb && c->kb_ta == ta) return;
    kb_drop(c);
    c->kb = ui_kb_create(c->app, ta, S_KEY_DONE, false, kb_done, ctx);
    if (!c->kb) return;
    c->kb_ta = ta;
    no_focus(c->kb);
}

/* the keyboard goes when its field does not show any more (another tab) */
static void kb_tick(lv_timer_t *t)
{
    pg_t *c = pg_of(lv_timer_get_user_data(t));
    if (c && c->kb && !lv_obj_is_visible(c->kb_ta)) kb_drop(c);
}

static bool h_load(void *ctx, void *buf, size_t cap, size_t *len)
{
    pg_t *c = pg_of(ctx);
    if (!c) return false;
    char key[16];
    p4_apps_settings_key(c->d, key);
    return smp_storage_load_blob(key, buf, cap, len) == ESP_OK;
}

static bool h_save(void *ctx, const void *buf, size_t len)
{
    pg_t *c = pg_of(ctx);
    if (!c) return false;
    char key[16];
    p4_apps_settings_key(c->d, key);     /* sealed with the profile */
    if (smp_storage_save_blob(key, buf, len) != ESP_OK) {
        ESP_LOGW(TAG, "%s: settings not stored", c->d->id);  // log-ok: an App ID
        return false;
    }
    return true;
}

static bool h_app_offered(void *ctx, const char *id)
{
    (void)ctx;
    return ui_app_page_offered(id);
}

static void open_async(void *arg)
{
    const sg_app_desc_t *d = arg;
    ui_page_t *p = ui_nav_find(&ui_pg_app);
    if (p && ui_nav_top() == p && sg_hooks_of(SG_HOOK_PAGE, d->id)) {
        /* without a transition: the App that goes is closed while the other
         * one is built (build), so there is no picture of it to move */
        ui_nav_replace(&ui_pg_app, (intptr_t)d, UI_TR_NONE);
    }
}

static void h_app_open(void *ctx, const char *id)
{
    const sg_app_desc_t *d = sg_apphost_find(id);
    if (pg_of(ctx) && d) lv_async_call(open_async, (void *)d);
}

static sg_app_err_t h_keep_awake(void *ctx)
{
    pg_t *c = pg_of(ctx);
    if (!c) return SG_APP_E_FAIL;
    if (!c->awake) ui_autolock_hold(UI_HOLD_BY_PAGE, true);
    c->awake = true;
    return SG_APP_OK;
}

static sg_app_err_t h_set_backlight(void *ctx, uint8_t percent)
{
    pg_t *c = pg_of(ctx);
    if (!c) return SG_APP_E_FAIL;
    c->light_pct = percent > 100 ? 100 : percent;
    return SG_APP_OK;
}

static sg_app_err_t h_pause_wifi(void *ctx)
{
    pg_t *c = pg_of(ctx);
    if (!c) return SG_APP_E_FAIL;
    if (!c->wifi) ui_dock_wifi_hold(true);
    c->wifi = true;
    return SG_APP_OK;
}

static sg_app_err_t h_hold_background(void *ctx)
{
    pg_t *c = pg_of(ctx);
    if (!c) return SG_APP_E_FAIL;
    if (!c->bg) {
        ui_bg_freeze(true);
        sg_apphost_ui(SG_UI_HIDDEN);
    }
    c->bg = true;
    return SG_APP_OK;
}

/* ---- over everything (SDK 3): the lamp with nothing on it, and no touch for
 * a Dock that is not in its place ---- */

static void cover_touch(lv_event_t *e)
{
    pg_t *c = pg_of(lv_event_get_user_data(e));
    if (!c || !c->state || !c->full || !c->bare) return;
    c->ops->touch(c->state, h_now_ms(NULL), c->hctx);
    /* the touch that ended the signal does nothing more */
    c = pg_of(lv_event_get_user_data(e));
    if (!c || !c->full) lv_indev_wait_release(lv_indev_active());
}

static void cover_sync(pg_t *c, void *ctx)
{
    bool lamp = c->full && c->bare;
    if (!c->cover) {
        if (!lamp && !c->shift) return;
        c->cover = ui_box(lv_layer_sys());      /* over the notes and dialogs too */
        lv_obj_set_style_bg_color(c->cover, lv_color_hex(C_WHITE), 0);
        lv_obj_set_clickable(c->cover, true);
        lv_obj_add_event_cb(c->cover, cover_touch, LV_EVENT_PRESSED, ctx);
    }
    lv_obj_set_style_bg_opa(c->cover, lamp ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
    lv_obj_set_pos(c->cover, 0, lamp ? 0 : SG_APP_PAGE_H);
    lv_obj_set_size(c->cover, UI_W, lamp ? UI_H : UI_H - SG_APP_PAGE_H);
    lv_obj_set_hidden(c->cover, !lamp && !c->shift);
    if (lamp) lv_obj_move_foreground(c->cover);
}

static void full_on(void *ctx, bool bare, bool lit)
{
    pg_t *c = pg_of(ctx);
    kb_drop(c);
    /* dark first: the white screen is drawn behind it, the App's first
     * light() shows it exactly on time. Or lit: the page on the screen is
     * white already, it stays while the lamp's own white is drawn, and only
     * then gets the lamp's brightness. */
    xSemaphoreTake(s_light_mu, portMAX_DELAY);
    pending_drop();
    s_li.lamp = true;
    s_li.on = true;
    s_li.last_on_us = lit ? esp_timer_get_time() : 0;
    s_li.pct = c->light_pct ? c->light_pct : (uint8_t)ui_brightness();
    sw_start();
    if (lit) sw_note(true, s_li.last_on_us, -1);
    else apply(false, -1);
    xSemaphoreGive(s_light_mu);
    c->full = true;
    c->bare = bare;
    if (bare) {
        cover_sync(c, ctx);
        ui_bg_freeze(true);
    } else {
        lv_obj_remove_flag(c->strip, LV_OBJ_FLAG_HIDDEN);
        ui_go_lamp(true);
        ui_statusbar_front();           /* hidden while ui_app_page_full() */
    }
    lv_refr_now(NULL);
    if (lit) {
        p4_backlight_set(s_li.pct);
        ESP_LOGI(TAG, "LAMP lit at %u %%", s_li.pct);
    }
}

static void full_off(void *ctx)
{
    pg_t *c = pg_of(ctx);
    xSemaphoreTake(s_light_mu, portMAX_DELAY);
    pending_drop();
    apply(false, -1);               /* dark while the page is drawn again */
    s_li.lamp = false;
    xSemaphoreGive(s_light_mu);
    c->full = false;
    if (c->bare) {
        cover_sync(c, ctx);
        ui_bg_freeze(false);
    } else {
        lv_obj_add_flag(c->strip, LV_OBJ_FLAG_HIDDEN);
        ui_go_lamp(false);
    }
    if (c->why != SG_APP_PAGE_LOCK) {
        if (c->bare) ui_go_shift_rest();        /* right after the light GO is there */
        lv_refr_now(NULL);
        p4_backlight_set(ui_brightness());
    }
    ui_app_page_light_report();
}

static void h_full_screen(void *ctx, bool on)
{
    pg_t *c = pg_of(ctx);
    if (!c || c->full == on) return;
    if (!on) full_off(ctx);
    else if (light_init()) full_on(ctx, false, false);
}

static bool h_lamp(void *ctx, sg_app_lamp_t how)
{
    pg_t *c = pg_of(ctx);
    const bool on = how != SG_APP_LAMP_OFF;
    if (!c || (on && !c->ops->touch)) return false;
    if (c->full == on) return !on || c->bare;
    if (!on) full_off(ctx);
    else if (light_init()) full_on(ctx, true, how == SG_APP_LAMP_LIT);
    return c->full == on;
}

static void h_dock_shift(void *ctx, int px)
{
    pg_t *c = pg_of(ctx);
    if (!c) return;
    px = LV_CLAMP(0, px, SG_APP_DOCK_AWAY);
    if (px == c->shift) return;
    bool from_place = c->shift == 0, to_place = px == 0;
    c->shift = px;
    if (from_place || to_place) {
        lv_obj_set_height(c->app, to_place ? SG_APP_PAGE_H : UI_H);
        cover_sync(c, ctx);
    }
    ui_go_shift(px);
}

static bool h_pixels(void *ctx, const sg_app_pixels_t *job)
{
    return pg_of(ctx) && ui_app_px(job);
}

/* ---- test builds: how a movement ran, from every_frame(true) to (false) ---- */

#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
static uint32_t s_mv_f0;
static int64_t s_mv_t0;

static void moves_start(void)
{
    ui_fps_start();
    ui_fps_gap_reset();
    s_mv_f0 = ui_fps_frames();
    s_mv_t0 = esp_timer_get_time();
}

static void moves_report(void)
{
    uint32_t gap, late, f = ui_fps_frames() - s_mv_f0;
    int64_t ms = (esp_timer_get_time() - s_mv_t0) / 1000;
    ui_fps_gap_get(&gap, &late);
    ui_fps_stop();
    uint32_t jobs, us;
    ui_app_px_stats(&jobs, &us);
    if (ms < 100) return;
    ESP_LOGI(TAG, "MOVED %lu frames in %lld ms (%lld a second), longest gap %lu us, %lu later than 25 ms, %lu pixel jobs in %lu us a frame",
             (unsigned long)f, (long long)ms, (long long)(f * 1000 / ms), (unsigned long)gap, (unsigned long)late,
             (unsigned long)jobs, (unsigned long)(f ? us / f : 0));
}
#else
static void moves_start(void)
{
}

static void moves_report(void)
{
}
#endif

static void h_every_frame(void *ctx, bool on)
{
    pg_t *c = pg_of(ctx);
    if (!c || c->every == on) return;
    c->every = on;
    ui_nav_every_frame(on);
    if (on) moves_start();
    else moves_report();
}

static bool h_picture(void *ctx, const void *jpeg, size_t len, uint16_t w, uint16_t h, uint8_t *out)
{
    if (!pg_of(ctx) || !jpeg || !out || !w || !h) return false;
    sg_image_t img;
    int64_t t0 = esp_timer_get_time();
    if (sg_image_decode(jpeg, len, w, h, SG_IMAGE_FIT, SG_IMAGE_BGR888, &img) != SG_IMAGE_OK) return false;
    bool ok = img.width == w && img.height == h && img.src_width == w && img.src_height == h;
    /* a copy: the decoder's memory belongs to the profile and goes at a lock */
    for (int y = 0; ok && y < h; y++) memcpy(out + (size_t)y * w * 3, img.pixels + (size_t)y * img.stride, (size_t)w * 3);
    sg_image_free(&img);
    ESP_LOGI(TAG, "picture %u x %u: %lld ms", w, h, (long long)((esp_timer_get_time() - t0) / 1000));
    return ok;
}

static const char *h_clipboard(void *ctx)
{
    return pg_of(ctx) ? ui_clip_get() : NULL;
}

static bool h_copy(void *ctx, const char *text)
{
    return pg_of(ctx) && text && ui_clip_set(text);
}

static void h_light(void *ctx, bool on)
{
    pg_t *c = pg_of(ctx);
    if (!c || !c->full) return;
    xSemaphoreTake(s_light_mu, portMAX_DELAY);
    pending_drop();
    apply(on, -1);
    xSemaphoreGive(s_light_mu);
}

static void h_light_at(void *ctx, uint32_t t_ms, bool on)
{
    pg_t *c = pg_of(ctx);
    if (!c || !c->full) return;
    int64_t now = esp_timer_get_time();
    /* t_ms is now_ms's 32 bit: the distance from now, safe across its wrap */
    int64_t in_us = (int64_t)(int32_t)(t_ms - (uint32_t)(now / 1000)) * 1000 - now % 1000;
    xSemaphoreTake(s_light_mu, portMAX_DELAY);
    pending_drop();
    if (in_us <= 0) apply(on, (int32_t)-in_us);
    else arm(now + in_us, on);
    xSemaphoreGive(s_light_mu);
}

static sg_app_err_t h_release(void *ctx)
{
    pg_t *c = pg_of(ctx);
    if (!c) return SG_APP_OK;
    if (c->full) full_off(ctx);
    if (c->wifi) ui_dock_wifi_hold(false);
    c->wifi = false;
    if (c->bg) {
        ui_bg_freeze(false);
        sg_apphost_ui(SG_UI_SHOWN);
    }
    c->bg = false;
    c->light_pct = 0;
    /* last: a lock that fell due waits until the signal is over */
    if (c->awake) ui_autolock_hold(UI_HOLD_BY_PAGE, false);
    c->awake = false;
    return SG_APP_OK;
}

/* ======================================================================
 * the page
 * ====================================================================*/

static void close_app(ui_page_t *p)
{
    pg_t *c = p->ctx;
    if (s_open != p || !c->state) return;
    void *st = c->state;
    c->state = NULL;
    kb_drop(c);
    if (c->ops->close) c->ops->close(st, c->why, c->hctx);
    h_release(p);                       /* whatever it did not give back */
    h_dock_shift(p, 0);
    h_every_frame(p, false);
    ui_app_px_close();
    if (c->cover) lv_obj_delete(c->cover);
    c->cover = NULL;
    s_open = NULL;
    ESP_LOGI(TAG, "%s: page closed (%s)", c->d->id, c->why == SG_APP_PAGE_LOCK ? "lock" : "closed");  // log-ok: an App ID
}

static void pop_retry(lv_timer_t *t)
{
    void *p = lv_timer_get_user_data(t);
    if (ui_nav_busy()) return;          /* the push still moves */
    lv_timer_delete(t);
    if (ui_nav_top() == p) ui_nav_pop();
}

/* a page that cannot show its App goes, as soon as it can */
static void leave(ui_page_t *p)
{
    lv_timer_create(pop_retry, RETRY_POP_MS, p);
}

static void build(ui_page_t *p)
{
    pg_t *c = p->ctx;
    c->d = (const sg_app_desc_t *)p->arg;
    c->why = SG_APP_PAGE_CLOSED;
    lv_obj_set_style_bg_color(p->root, lv_color_hex(UI_C_BACKGROUND), 0);
    lv_obj_set_style_bg_opa(p->root, LV_OPA_COVER, 0);
    lv_obj_remove_flag(p->root, LV_OBJ_FLAG_SCROLLABLE);
    const sg_hook_t *h = sg_hooks_of(SG_HOOK_PAGE, c->d->id);
    if (!h || !h->ops) {
        leave(p);
        return;
    }
    c->ops = h->ops;
    c->hctx = h->ctx;

    c->strip = ui_box(p->root);
    lv_obj_set_pos(c->strip, 0, SG_APP_PAGE_H);
    lv_obj_set_size(c->strip, UI_W, UI_H - SG_APP_PAGE_H);
    lv_obj_set_style_bg_color(c->strip, lv_color_hex(C_WHITE), 0);
    lv_obj_set_style_bg_opa(c->strip, LV_OPA_COVER, 0);
    lv_obj_add_flag(c->strip, LV_OBJ_FLAG_HIDDEN);

    c->app = ui_box(p->root);
    lv_obj_set_pos(c->app, 0, 0);
    lv_obj_set_size(c->app, SG_APP_PAGE_W, SG_APP_PAGE_H);
    lv_obj_remove_flag(c->app, LV_OBJ_FLAG_SCROLLABLE);

    c->host = (sg_app_page_host_t){
        .ctx = p, .lang = ui_lang() == UI_LANG_DE ? SG_APP_LANG_DE : SG_APP_LANG_EN,
        .now_ms = h_now_ms, .close = h_close, .keyboard = h_keyboard, .load = h_load, .save = h_save,
        .app_offered = h_app_offered, .app_open = h_app_open, .keep_awake = h_keep_awake,
        .set_backlight = h_set_backlight, .pause_wifi = h_pause_wifi, .hold_background = h_hold_background,
        .release = h_release, .full_screen = h_full_screen, .light = h_light, .light_at = h_light_at,
        .lamp = h_lamp, .dock_shift = h_dock_shift, .every_frame = h_every_frame, .picture = h_picture,
        .pixels = h_pixels, .clipboard = h_clipboard, .copy = h_copy,
    };
    if (s_open && s_open != p) close_app(s_open);       /* one App open at a time */
    s_open = p;
    int64_t t0 = esp_timer_get_time();
    c->state = c->ops->open(c->app, &c->host, c->hctx);
    if (!c->state) {
        ESP_LOGE(TAG, "%s: its page could not be built", c->d->id);  // log-ok: an App ID
        s_open = NULL;
        ui_toast(ui_str(S_APP_NO_PAGE));
        leave(p);
        return;
    }
    c->tick = lv_timer_create(kb_tick, KB_TICK_MS, p);
    ESP_LOGI(TAG, "%s: page opened in %lld ms", c->d->id, (long long)((esp_timer_get_time() - t0) / 1000));  // log-ok: an App ID
}

static void destroy(ui_page_t *p)
{
    pg_t *c = p->ctx;
    close_app(p);
    if (c->tick) lv_timer_delete(c->tick);
    c->tick = NULL;
}

static bool back(ui_page_t *p)
{
    pg_t *c = p->ctx;
    return s_open == p && c->state && c->ops->back && c->ops->back(c->state, c->hctx);
}

const ui_page_def_t ui_pg_app = {
    .name = "app",
    .build = build,
    .destroy = destroy,
    .back = back,
    .ctx_size = sizeof(pg_t),
    .go = UI_GO_HOME,
    .go_hold = true,            /* the security centre, unless the App claims the hold */
};

/* ======================================================================
 * the rest of the UI
 * ====================================================================*/

bool ui_app_page_offered(const char *id)
{
    return sg_apphost_active(id) && sg_hooks_of(SG_HOOK_PAGE, id) != NULL;
}

static pg_t *top_pg(void)
{
    ui_page_t *p = ui_nav_top();
    if (!p || p != s_open) return NULL;
    pg_t *c = p->ctx;
    return c->state ? c : NULL;
}

static bool is_app(const ui_page_def_t *def)
{
    return def == &ui_pg_app;
}

bool ui_app_page_open(const char *id)
{
    const sg_app_desc_t *d = sg_apphost_find(id);
    if (!d || !ui_app_page_offered(id) || ui_nav_busy()) return false;
    if (ui_nav_find(&ui_pg_app)) ui_nav_drop_from(is_app);
    ui_nav_push(&ui_pg_app, (intptr_t)d, UI_TR_PUSH);
    return true;
}

bool ui_app_page_in_front(void)
{
    return top_pg() != NULL;
}

bool ui_app_page_shown(const char *id)
{
    const pg_t *c = top_pg();
    return c && strcmp(c->d->id, id) == 0;
}

void ui_app_page_sync(void)
{
    ui_page_t *p = ui_nav_find(&ui_pg_app);
    if (!p) return;
    const pg_t *c = p->ctx;
    if (c->d && sg_hooks_of(SG_HOOK_PAGE, c->d->id)) return;
    ui_nav_drop_from(is_app);
}

ui_app_lock_t ui_app_page_lock(void)
{
    ui_page_t *p = ui_nav_find(&ui_pg_app);
    if (!p) return UI_APP_LOCK_NONE;
    ui_nav_lock_cut();                  /* no transition moves while it goes */
    pg_t *c = p->ctx;
    c->why = SG_APP_PAGE_LOCK;
    bool lamp = c->full;
    if (lamp) {
        /* the light goes off before anything else happens */
        h_light(p, false);
    }
    close_app(p);                       /* the App hears it first */
    ui_nav_drop_from(is_app);
    return lamp ? UI_APP_LOCK_LAMP : UI_APP_LOCK_CLOSED;
}

bool ui_app_page_full(void)
{
    const pg_t *c = s_open ? s_open->ctx : NULL;
    return c && (c->full || c->shift);
}

bool ui_app_page_go(sg_app_go_t ev)
{
    pg_t *c = top_pg();
    return c && c->ops->go && c->ops->go(c->state, ev, c->hctx);
}

bool ui_app_page_hold_claimed(void)
{
    pg_t *c = top_pg();
    if (!c) return false;
    /* SDK 4: the App is asked, its pages are not all the same */
    const sg_app_more_t *m = c->d->more;
    return m && m->page_holds ? m->page_holds(c->state, m->ctx) : (c->ops->flags & SG_APP_PAGE_GO_HOLD) != 0;
}
