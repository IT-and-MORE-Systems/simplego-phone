/**
 * SimpleGo - ui_dock.c
 * Phone 19: the Dock's side handles and the lock settings (ui_dock.h),
 * Phone 40: the slots, GO's double tap and hold from the App host's keys
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_dock.h"
#include "ui_main.h"
#include "ui_strings.h"
#include "ui_apps.h"
#include "screens/ui_app_page.h"
#include "screens/ui_screens.h"
#include "widgets/ui_go.h"
#include "widgets/ui_statusbar.h"
#include "theme/ui_theme.h"
#include "simplego_core.h"
#include "p4_wifi.h"
#include "p4_apps.h"
#include "p4_tor.h"
#include "ui_prefs_rules.h"
#include "sg_profile.h"

#include <stdio.h>
#include <string.h>
#include "esp_log.h"

static const char *TAG = "UI_DOCK";

#define DOCK_KEY        "ui_dock"

typedef ui_dock_rec_t dock_t;       /* ui_prefs_rules.h */

_Static_assert(UI_DOCK_SLOT_N == UI_DOCK_SLOTS && UI_DOCK_HINT_N == UI_HINT_COUNT && UI_DOCK_HOLD_N == UI_HOLD_N,
               "the record's limits");

#define DOCK_DEFAULT UI_DOCK_REC_DEFAULT

static dock_t s_dock = DOCK_DEFAULT;
static bool s_muted;
static bool s_held;             /* Apps 16: a signal holds the Wi-Fi off */
static bool s_mute_applied;     /* what the Wi-Fi was last switched to */
static volatile bool s_mute_busy;

static void save(void)
{
    if (smp_storage_save_blob(DOCK_KEY, &s_dock, sizeof(s_dock)) != ESP_OK) {
        ESP_LOGW(TAG, "dock settings not stored");
    }
}

void ui_dock_load(void)
{
    uint8_t rec[sizeof(dock_t) + 1];
    size_t n = 0;
    if (smp_storage_load_blob(DOCK_KEY, rec, sizeof(rec), &n) != ESP_OK) n = 0;
    ui_dock_decode(&s_dock, rec, n);
    ESP_LOGI(TAG, "dock: right %u, left %u, hint %u, lock %u, hold %u", s_dock.right, s_dock.left,
             s_dock.hint, s_dock.lock, s_dock.hold);  // log-ok: setting numbers, no user data
    ui_go_handles_sync();
}

ui_hint_t ui_dock_hint(void)
{
    return (ui_hint_t)s_dock.hint;
}

void ui_dock_hint_set(ui_hint_t h)
{
    if (h > UI_HINT_COUNT || h == s_dock.hint) return;
    s_dock.hint = (uint8_t)h;
    save();
    ESP_LOGI(TAG, "hint: %u", h);  // log-ok: setting number
    ui_go_handles_sync();
}

ui_lock_kind_t ui_dock_lock_kind(void)
{
    return (ui_lock_kind_t)s_dock.lock;
}

bool ui_dock_status_bar(void)
{
    return s_dock.status_bar != 0;
}

void ui_dock_status_bar_set(bool on)
{
    if ((s_dock.status_bar != 0) == on) return;
    s_dock.status_bar = on ? 1 : 0;
    save();
    ui_go_status_bar_sync();
}

/* ---- mute ---- */

static void mute_work(void *arg)
{
    bool on = (bool)(intptr_t)arg;
    if (on) p4_wifi_stop();
    else p4_wifi_start();
}

static void wifi_apply(void);

static void mute_done(void *arg)
{
    s_mute_applied = (bool)(intptr_t)arg;
    s_mute_busy = false;
    /* switched again while the Wi-Fi was being switched: once more */
    if ((s_muted || s_held) != s_mute_applied) wifi_apply();
}

/* the Wi-Fi off while muted or held, on the worker */
static void wifi_apply(void)
{
    bool off = s_muted || s_held;
    if (s_mute_busy || off == s_mute_applied) return;
    /* a Deactivated lock takes the Wi-Fi down itself (p4_main): no switch
     * back on behind it */
    if (ui_lock_profile_goes()) return;
    s_mute_busy = true;
    if (!ui_work(mute_work, mute_done, (void *)(intptr_t)off)) {
        s_mute_busy = false;
        ESP_LOGE(TAG, "Wi-Fi switch: no worker");
    }
}

void ui_dock_wifi_hold(bool on)
{
    if (on == s_held) return;
    s_held = on;
    ESP_LOGI(TAG, "Wi-Fi %s by a signal", on ? "held off" : "let go");  // log-ok: fixed words
    wifi_apply();
}

bool ui_dock_muted(void)
{
    return s_muted;
}

void ui_dock_mute_set(bool on)
{
    if (on != s_muted) {
        s_muted = on;
        ESP_LOGI(TAG, "mute %s", on ? "on" : "off");  // log-ok: fixed state
        ui_go_handles_sync();
    }
    wifi_apply();
}

void ui_dock_mute_forget(void)
{
    s_muted = false;
    s_held = false;
    s_mute_applied = false;
}

/* ---- the functions ---- */

static const struct {
    const char *token;
    ui_str_t name, sub;
} s_fn[UI_DFN_N] = {
    [UI_DFN_FREE] = { SG_DOCK_FREE, S_DK_FREE, S_FN_FREE_SUB },
    [UI_DFN_STANDBY] = { "host/standby", S_DK_STANDBY, S_FN_STANDBY_SUB },
    [UI_DFN_DEACTIVATE] = { "host/deactivate", S_DK_DEACT, S_FN_DEACT_SUB },
    [UI_DFN_MUTE] = { "host/mute", S_DK_MUTE, S_FN_MUTE_SUB },
    [UI_DFN_MEMORY] = { P4_APP_INCOGNITO_ID "/memory_hint", S_FN_MEMORY, S_FN_MEMORY_SUB },
    [UI_DFN_COUNT_HINT] = { P4_APP_INCOGNITO_ID "/count_hint", S_FN_COUNT, S_FN_COUNT_SUB },
    [UI_DFN_NEW_ID] = { "host/new_identity", S_FN_NEWID, S_FN_NEWID_SUB },
    [UI_DFN_CHECKIN] = { P4_APP_MONEYPENNY_ID "/checkin", S_FN_CHECKIN, S_FN_CHECKIN_SUB },
};

bool ui_dfn_offered(ui_dfn_t f)
{
    switch (f) {
    case UI_DFN_MEMORY:
    case UI_DFN_COUNT_HINT:
        return ui_app_active(UI_APP_INCOGNITO);     /* the calculator shows them */
    case UI_DFN_NEW_ID:
        return ui_app_active(UI_APP_TOR) && p4_tor_rebuild_supported();
    case UI_DFN_CHECKIN:
        return ui_app_active(UI_APP_MONEYPENNY);
    default:
        return f < UI_DFN_N;
    }
}

ui_str_t ui_dfn_name(ui_dfn_t f)
{
    return s_fn[f < UI_DFN_N ? f : UI_DFN_FREE].name;
}

ui_str_t ui_dfn_sub(ui_dfn_t f)
{
    if (f == UI_DFN_STANDBY && sg_profile_calc_enabled()) return S_FN_CALC_SUB;
    return s_fn[f < UI_DFN_N ? f : UI_DFN_FREE].sub;
}

const lv_image_dsc_t *ui_dfn_icon(ui_dfn_t f, bool dark, bool on)
{
    switch (f) {
    case UI_DFN_STANDBY: return dark ? &ui_img_dk_moon_dark : &ui_img_dk_moon;
    case UI_DFN_DEACTIVATE: return dark ? &ui_img_dk_power_dark : &ui_img_dk_power;
    case UI_DFN_MUTE:
        if (dark) return &ui_img_dk_bellx_dark;
        return on ? &ui_img_dk_bellx : &ui_img_dk_bell;
    case UI_DFN_MEMORY: return dark ? &ui_img_dk_m_dark : &ui_img_dk_m;
    case UI_DFN_COUNT_HINT: return dark ? &ui_img_dk_count_dark : &ui_img_dk_count;
    case UI_DFN_NEW_ID: return dark ? &ui_img_dk_onion_dark : &ui_img_dk_onion;
#if CONFIG_SIMPLEGO_APP_MONEYPENNY
    case UI_DFN_CHECKIN: return dark ? &ui_img_dk_checkin_dark : &ui_img_dk_checkin;
#endif
    default: return NULL;
    }
}

static ui_dfn_t fn_of(const char *token)
{
    if (strcmp(token, SG_DOCK_HOST_LOCK) == 0) return UI_DFN_STANDBY;
    for (int f = 1; f < UI_DFN_N; f++) {
        if (strcmp(token, s_fn[f].token) == 0) return ui_dfn_offered((ui_dfn_t)f) ? (ui_dfn_t)f : UI_DFN_FREE;
    }
    return UI_DFN_FREE;
}

/* an App's own function (SDK 4: one that opens the App's page where it says) */
static void app_fn(const char *token)
{
    const sg_quickfn_t *q = sg_apphost_quickfn(token);
    const char *slash = strrchr(token, '/');
    char id[SG_TOKEN_MAX];
    if (!q || !q->run || !slash) return;
    snprintf(id, sizeof(id), "%.*s", (int)(slash - token), token);
    const sg_app_desc_t *d = sg_apphost_find(id);
    if (q->run(q->ctx) != SG_APP_OK || !d->more || !(d->more->flags & SG_APP_QUICK_OPENS_PAGE)) return;
    ui_app_page_open(id);           /* one that is open opens anew, at that place */
}

void ui_dfn_run(ui_dfn_t f)
{
    switch (f) {
    case UI_DFN_STANDBY: ui_lock_standby(); break;
    case UI_DFN_DEACTIVATE: ui_lock_deactivate(); break;
    case UI_DFN_MUTE: ui_dock_quick_mute(); break;
    case UI_DFN_MEMORY: ui_dock_quick_hint(UI_HINT_MEMORY); break;
    case UI_DFN_COUNT_HINT: ui_dock_quick_hint(UI_HINT_COUNT); break;
    case UI_DFN_NEW_ID: ui_security_new_identity(); break;
    case UI_DFN_CHECKIN: app_fn(s_fn[f].token); break;
    default: break;
    }
}

/* ---- the slots ---- */

static sg_dock_key_t key_of(int side, int i)
{
    return (sg_dock_key_t)((side == UI_DOCK_RIGHT ? SG_DOCK_RIGHT_1 : SG_DOCK_LEFT_1) + i);
}

ui_dfn_t ui_dock_slot(int side, int i)
{
    if (i < 0 || i >= UI_DOCK_SLOTS) return UI_DFN_FREE;
    return fn_of(sg_dock_get(key_of(side, i)));
}

bool ui_dock_slot_set(int side, int i, ui_dfn_t f)
{
    if (i < 0 || i >= UI_DOCK_SLOTS || f >= UI_DFN_N || !ui_dfn_offered(f)) return false;
    bool ok = sg_dock_set(key_of(side, i), s_fn[f].token);
    ui_go_handles_sync();
    return ok;
}

int ui_dock_chosen(int side)
{
    int i = side == UI_DOCK_RIGHT ? s_dock.right : s_dock.left;
    if (ui_dock_slot(side, i) != UI_DFN_FREE) return i;
    for (int k = 0; k < UI_DOCK_SLOTS; k++) {
        if (ui_dock_slot(side, k) != UI_DFN_FREE) return k;
    }
    return -1;
}

void ui_dock_choose(int side, int i)
{
    if (i < 0 || i >= UI_DOCK_SLOTS) return;
    uint8_t *sel = side == UI_DOCK_RIGHT ? &s_dock.right : &s_dock.left;
    if (*sel == i) return;
    *sel = (uint8_t)i;
    save();
    ESP_LOGI(TAG, "%s handle: slot %d", side == UI_DOCK_RIGHT ? "right" : "left", i + 1);  // log-ok: numbers
    ui_go_handles_sync();
}

void ui_dock_slot_next(int side, int i)
{
    if (i < 0 || i >= UI_DOCK_SLOTS) return;
    int j = (i + 1) % UI_DOCK_SLOTS;
    char a[SG_TOKEN_MAX], b[SG_TOKEN_MAX];
    snprintf(a, sizeof(a), "%s", sg_dock_get(key_of(side, i)));
    snprintf(b, sizeof(b), "%s", sg_dock_get(key_of(side, j)));
    sg_dock_set(key_of(side, i), b);
    sg_dock_set(key_of(side, j), a);
    /* the handle stays with its function */
    uint8_t *sel = side == UI_DOCK_RIGHT ? &s_dock.right : &s_dock.left;
    if (*sel == i) *sel = (uint8_t)j;
    else if (*sel == j) *sel = (uint8_t)i;
    save();
    ui_go_handles_sync();
}

ui_dfn_t ui_dock_handle(int side)
{
    int i = ui_dock_chosen(side);
    return i < 0 ? UI_DFN_FREE : ui_dock_slot(side, i);
}

void ui_dock_tap(int side)
{
    ui_dfn_run(ui_dock_handle(side));
}

bool ui_dock_handle_on(int side)
{
    switch (ui_dock_handle(side)) {
    case UI_DFN_MUTE: return s_muted;
    case UI_DFN_MEMORY: return s_dock.hint == UI_HINT_MEMORY;
    case UI_DFN_COUNT_HINT: return s_dock.hint == UI_HINT_COUNT;
    default: return false;
    }
}

/* ---- the templates ---- */

bool ui_dock_custom(void)
{
    return strcmp(sg_dock_get(SG_DOCK_PACKAGE), "custom") == 0;
}

/* the ready assignment "Security", as far as its functions are there */
static void security_slots(void)
{
    bool inc = ui_app_active(UI_APP_INCOGNITO);
    const ui_dfn_t right[UI_DOCK_SLOTS] = { UI_DFN_STANDBY, UI_DFN_DEACTIVATE, UI_DFN_FREE, UI_DFN_FREE };
    const ui_dfn_t left[UI_DOCK_SLOTS] = { UI_DFN_MUTE, inc ? UI_DFN_MEMORY : UI_DFN_FREE,
                                           inc ? UI_DFN_COUNT_HINT : UI_DFN_FREE, UI_DFN_FREE };
    for (int i = 0; i < UI_DOCK_SLOTS; i++) {
        sg_dock_set(key_of(UI_DOCK_RIGHT, i), s_fn[right[i]].token);
        sg_dock_set(key_of(UI_DOCK_LEFT, i), s_fn[left[i]].token);
    }
    s_dock.right = s_dock.left = 0;
}

void ui_dock_template_set(bool custom)
{
    sg_dock_set(SG_DOCK_PACKAGE, custom ? "custom" : "security");
    if (!custom) {
        security_slots();
        ui_dock_double_tap_set(UI_DFN_STANDBY);
    }
    save();
    ESP_LOGI(TAG, "template %s", custom ? "custom" : "security");  // log-ok: fixed words
    ui_go_handles_sync();
}

/* ---- GO ---- */

ui_dfn_t ui_dock_double_tap_fn(void)
{
    return fn_of(sg_dock_get(SG_DOCK_DOUBLE_TAP));
}

void ui_dock_double_tap_set(ui_dfn_t f)
{
    if (f == UI_DFN_FREE || f >= UI_DFN_N || !ui_dfn_offered(f)) return;
    sg_dock_set(SG_DOCK_DOUBLE_TAP, s_fn[f].token);
    /* auto-lock and Lock now follow as long as it is a lock */
    if (f == UI_DFN_STANDBY || f == UI_DFN_DEACTIVATE) {
        uint8_t k = f == UI_DFN_DEACTIVATE ? UI_LOCK_DEACTIVATED : UI_LOCK_STANDBY;
        if (k != s_dock.lock) {
            s_dock.lock = k;
            save();
        }
    }
    ESP_LOGI(TAG, "double tap: %s", s_fn[f].token);  // log-ok: a token
}

ui_hold_t ui_dock_hold(void)
{
    return (ui_hold_t)s_dock.hold;
}

void ui_dock_hold_set(ui_hold_t h)
{
    if (h >= UI_HOLD_N || h == s_dock.hold) return;
    s_dock.hold = (uint8_t)h;
    save();
    ESP_LOGI(TAG, "GO hold: %u", h);  // log-ok: setting number
}

ui_str_t ui_dock_hold_name(ui_hold_t h)
{
    return h == UI_HOLD_STANDBY ? S_DK_STANDBY : h == UI_HOLD_DEACTIVATE ? S_DK_DEACT : S_GO_CENTRE;
}

/* ---- an App's usual places ---- */

/* one side: what it holds but the App's own, then the App's */
static void side_places(int side, const char *app_id, const char *const *want)
{
    size_t al = strlen(app_id);
    ui_dfn_t own[UI_DOCK_SLOTS], a[UI_DOCK_SLOTS];
    int no = 0, n = 0;
    for (int i = 0; i < UI_DOCK_SLOTS; i++) {
        if (want[i] && strncmp(want[i], app_id, al) == 0 && want[i][al] == '/') {
            ui_dfn_t f = fn_of(want[i]);
            if (f != UI_DFN_FREE) own[no++] = f;
        }
    }
    if (!no) return;
    for (int i = 0; i < UI_DOCK_SLOTS && n < UI_DOCK_SLOTS - no; i++) {
        const char *t = sg_dock_get(key_of(side, i));
        ui_dfn_t f = ui_dock_slot(side, i);
        if (f != UI_DFN_FREE && !(strncmp(t, app_id, al) == 0 && t[al] == '/')) a[n++] = f;
    }
    if (!n) {
        for (int i = 0; i < UI_DOCK_SLOTS && n < UI_DOCK_SLOTS - no; i++) {
            if (want[i] && strncmp(want[i], "host/", 5) == 0 && fn_of(want[i]) != UI_DFN_FREE) a[n++] = fn_of(want[i]);
        }
    }
    for (int i = 0; i < no; i++) a[n++] = own[i];
    while (n < UI_DOCK_SLOTS) a[n++] = UI_DFN_FREE;
    for (int i = 0; i < UI_DOCK_SLOTS; i++) sg_dock_set(key_of(side, i), s_fn[a[i]].token);
}

void ui_dock_places(const char *app_id, const sg_pkg_proposal_t *p)
{
    if (p->double_tap) ui_dock_double_tap_set(fn_of(p->double_tap));
    side_places(UI_DOCK_LEFT, app_id, p->left);
    side_places(UI_DOCK_RIGHT, app_id, p->right);
    ESP_LOGI(TAG, "%s: its usual places taken", app_id);  // log-ok: an App ID
    ui_go_handles_sync();
}

/* ---- mute and hints ---- */

void ui_dock_quick_mute(void)
{
    ui_dock_mute_set(!s_muted);
    /* Phone 19: the status bar says it; without the bar a toast */
    if (ui_dock_status_bar()) ui_statusbar_mute(s_muted);
    else ui_toast(ui_str(s_muted ? S_DOCK_MUTE_ON : S_DOCK_MUTE_OFF));
}

void ui_dock_quick_hint(ui_hint_t h)
{
    char t[64];
    ui_dock_hint_set(s_dock.hint == h ? UI_HINT_NONE : h);
    if (s_dock.hint == UI_HINT_NONE) {
        ui_toast(ui_str(S_DOCK_HINT_OFF));
    } else {
        snprintf(t, sizeof(t), ui_str(S_DOCK_HINT_ON), h == UI_HINT_MEMORY ? "M" : "( 3");
        ui_toast(t);
    }
}

/* ---- Phone 26: the Dock's keys ---- */

void ui_dock_keys_load(void)
{
    /* today's Dock (the "Security" assignment as far as its functions exist
     * now: Profile B and Erase all come with the host's functions) */
    static const char *defaults[SG_DOCK_KEY_COUNT] = {
        [SG_DOCK_PACKAGE] = "security",
        [SG_DOCK_RIGHT_1] = "host/standby",
        [SG_DOCK_RIGHT_2] = "host/deactivate",
        [SG_DOCK_RIGHT_3] = SG_DOCK_FREE,
        [SG_DOCK_RIGHT_4] = SG_DOCK_FREE,
        [SG_DOCK_LEFT_1] = "host/mute",
        [SG_DOCK_LEFT_2] = P4_APP_INCOGNITO_ID "/memory_hint",
        [SG_DOCK_LEFT_3] = P4_APP_INCOGNITO_ID "/count_hint",
        [SG_DOCK_LEFT_4] = SG_DOCK_FREE,
        [SG_DOCK_DOUBLE_TAP] = NULL,
    };
    defaults[SG_DOCK_DOUBLE_TAP] = s_dock.lock == UI_LOCK_DEACTIVATED ? "host/deactivate" : "host/standby";
    sg_dock_load(defaults);
    /* Phone 40: until now the Dock showed Standby and Deactivated on the
     * right and Mute (and, with Incognito, the two hints) on the left,
     * whatever its keys said (they could have been freed while an App was
     * off, and nothing could change them). Carried over once as it showed,
     * the chosen slots kept, so nobody loses an assignment */
    if (!s_dock.carried) {
        uint8_t r = s_dock.right, l = s_dock.left;
        sg_dock_set(SG_DOCK_PACKAGE, "security");
        security_slots();
        s_dock.right = r;
        s_dock.left = l;
        s_dock.carried = 1;
        save();
        ESP_LOGI(TAG, "the Dock carried over as it showed");  // log-ok: fixed words
    }
    ui_go_handles_sync();
}

void ui_dock_test_uncarried(void)
{
    s_dock.carried = 0;
    save();
}

void ui_dock_quick_lock(void)
{
    ui_lock_now();
}

void ui_dock_double_tap(void)
{
    const char *t = sg_dock_get(SG_DOCK_DOUBLE_TAP);
    ui_dfn_t f = fn_of(t);
    ESP_LOGI(TAG, "double tap: %s", t);  // log-ok: a token (an App ID and a function name)
    if (f == UI_DFN_FREE) ui_lock_now();
    else ui_dfn_run(f);
}
