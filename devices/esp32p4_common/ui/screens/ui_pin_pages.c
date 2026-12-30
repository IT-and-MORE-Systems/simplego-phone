/**
 * SimpleGo - ui_pin_pages.c
 * Phone 37: Settings > Lock (the host's lock) and the pages of the PIN:
 * set it (twice), change it, switch it off (the present one first), and the
 * present one before Incognito takes its place.
 *
 * The key store calls (sg_profile.h) derive a key, about half a second:
 * they run on the UI worker; a page that is gone when one returns ignores
 * the result. PINs are wiped as soon as they are used.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_screens.h"
#include "widgets/ui_pin_pad.h"
#include "sg_profile.h"
#include "ui_apps.h"
#include "ui_standby.h"

#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "sodium.h"

static const char *TAG = "UI_PIN";

static uint32_t s_serial;

static void back(lv_event_t *e)
{
    (void)e;
    ui_nav_pop();
}

/* ======================================================================
 * the PIN page (arg: ui_pin_mode_t)
 * ====================================================================*/

typedef enum { PH_PRESENT = 0, PH_NEW, PH_AGAIN } phase_t;
typedef enum { OP_CHECK = 0, OP_SET, OP_OFF } op_t;

typedef struct {
    uint32_t serial;
    phase_t phase;
    bool busy, waits;
    char chosen[SG_PIN_MAX + 1];
    lv_obj_t *title, *pad;
    lv_obj_t *weak;                 /* Phone 39: what fewer than PIN_STRONG digits are worth */
} pin_ctx_t;

#define PIN_STRONG 6

typedef struct {
    op_t op;
    int rc;
    uint32_t serial;
    char pin[SG_PIN_MAX + 1];
} job_t;

/* Fewer than six digits protect against the one who holds the Phone and
 * types, not against the one who reads its chip: said while it is so */
static void weak_note(void *user)
{
    ui_page_t *p = user;
    pin_ctx_t *c = p->ctx;
    if (!c->weak) return;
    bool hide = c->phase != PH_NEW || ui_pin_pad_count(c->pad) >= PIN_STRONG;
    if (lv_obj_is_hidden(c->weak) != hide) lv_obj_set_hidden(c->weak, hide);
}

static void texts(ui_page_t *p)
{
    static const ui_str_t t[] = { S_PIN_PRESENT, S_PIN_NEW, S_PIN_AGAIN };
    static const ui_str_t x[] = { S_PIN_ENTER, S_PIN_NEW_TEXT, S_PIN_AGAIN_TEXT };
    pin_ctx_t *c = p->ctx;
    lv_label_set_text(c->title, ui_str(t[c->phase]));
    ui_pin_pad_text(c->pad, ui_str(x[c->phase]), false);
    weak_note(p);
}

static void done(ui_page_t *p, ui_str_t said)
{
    ui_page_t *l = ui_nav_find(&ui_pg_set_lock);
    if (l) l->dirty = true;
    ui_page_t *st = ui_nav_find(&ui_pg_settings);
    if (st) st->dirty = true;
    (void)p;
    ui_toast(ui_str(said));
    ui_nav_pop();
}

static void job_run(void *arg)
{
    job_t *j = arg;
    switch (j->op) {
    case OP_CHECK: j->rc = sg_profile_check(j->pin); break;
    case OP_SET: j->rc = sg_profile_pin_set(j->pin); break;
    case OP_OFF: j->rc = sg_profile_pin_off(); break;
    }
    sodium_memzero(j->pin, sizeof(j->pin));
}

static void job_done(void *arg);

static void job_start(ui_page_t *p, op_t op, const char *pin)
{
    pin_ctx_t *c = p->ctx;
    job_t *j = lv_malloc_zeroed(sizeof(*j));
    if (!j) return;
    j->op = op;
    j->serial = c->serial;
    if (pin) snprintf(j->pin, sizeof(j->pin), "%s", pin);
    if (!ui_work(job_run, job_done, j)) {
        sodium_memzero(j, sizeof(*j));
        lv_free(j);
        return;
    }
    c->busy = true;
    ui_pin_pad_enable(c->pad, false);
}

static void job_done(void *arg)
{
    job_t j = *(job_t *)arg;
    lv_free(arg);
    ui_page_t *p = ui_nav_find(&ui_pg_pin);
    pin_ctx_t *c = p ? p->ctx : NULL;
    if (!c || c->serial != j.serial) return;
    c->busy = false;
    ui_pin_pad_enable(c->pad, true);
    if (j.rc < 0) {
        ESP_LOGE(TAG, "key store call %d: %d", (int)j.op, j.rc);  // log-ok: numbers
        sodium_memzero(c->chosen, sizeof(c->chosen));
        ui_pin_pad_clear(c->pad);
        if (j.rc != SG_PROFILE_WAIT) ui_pin_pad_text(c->pad, ui_str(S_CC_FAILED), true);
        return;
    }
    switch (j.op) {
    case OP_CHECK:
        if (j.rc != 1) {
            ui_pin_pad_text(c->pad, ui_str(S_PIN_WRONG), true);
            ui_pin_pad_wrong(c->pad);
            break;
        }
        ui_pin_pad_clear(c->pad);
        if (p->arg == UI_PIN_OFF) {
            job_start(p, OP_OFF, NULL);
        } else if (p->arg == UI_PIN_INCOGNITO) {
            ui_nav_push(&ui_pg_code, UI_CODE_ON, UI_TR_PUSH);
        } else {
            c->phase = PH_NEW;
            texts(p);
        }
        break;
    case OP_SET:
        done(p, S_PIN_SET_DONE);
        break;
    case OP_OFF:
        done(p, S_PIN_OFF_DONE);
        break;
    }
}

static void typed(const char *pin, void *user)
{
    ui_page_t *p = user;
    pin_ctx_t *c = p->ctx;
    if (c->busy) return;
    switch (c->phase) {
    case PH_PRESENT:
        job_start(p, OP_CHECK, pin);
        break;
    case PH_NEW:
        snprintf(c->chosen, sizeof(c->chosen), "%s", pin);
        c->phase = PH_AGAIN;
        ui_pin_pad_clear(c->pad);
        texts(p);
        break;
    case PH_AGAIN:
        if (strcmp(pin, c->chosen) != 0) {
            /* not the same: both once more */
            sodium_memzero(c->chosen, sizeof(c->chosen));
            c->phase = PH_NEW;
            texts(p);
            ui_pin_pad_text(c->pad, ui_str(S_PIN_DIFFER), true);
            ui_pin_pad_wrong(c->pad);
            break;
        }
        sodium_memzero(c->chosen, sizeof(c->chosen));
        job_start(p, OP_SET, pin);
        break;
    }
}

/* wrong entries wait here as they do in front of the locked device */
static void pin_tick(ui_page_t *p)
{
    pin_ctx_t *c = p->ctx;
    if (c->busy || c->phase != PH_PRESENT) return;
    uint32_t ms = sg_profile_pin_wait_ms();
    if (ms > 0) {
        char x[64];
        unsigned secs = (unsigned)((ms + 999) / 1000);
        snprintf(x, sizeof(x), ui_str(S_PIN_WAIT), secs / 60, secs % 60);
        ui_pin_pad_text(c->pad, x, true);
        ui_pin_pad_enable(c->pad, false);
        c->waits = true;
    } else if (c->waits) {
        c->waits = false;
        ui_pin_pad_enable(c->pad, true);
        texts(p);
    }
}

static void pin_build(ui_page_t *p)
{
    pin_ctx_t *c = p->ctx;
    c->serial = ++s_serial;
    c->phase = p->arg == UI_PIN_SET ? PH_NEW : PH_PRESENT;
    c->pad = ui_pin_pad(p->root, false, typed, p);
    ui_topbar(p->root, ui_str(S_PIN), back, NULL);
    c->title = ui_label_center(p->root, UI_F_SCREEN, UI_C_TEXT, 30, UI_W - 48, "");
    lv_obj_set_pos(c->title, 24, UI_TOPBAR_H + 40);
    if (p->arg == UI_PIN_INCOGNITO) {
        /* said before: the calculator takes the PIN's place */
        lv_obj_t *w = ui_label_center(p->root, UI_F_SUB, UI_C_WARNING, 20, UI_W - 48, ui_str(S_AI_ENDS_PIN));
        lv_obj_set_pos(w, 24, UI_TOPBAR_H + 82);
    } else if (p->arg == UI_PIN_SET || p->arg == UI_PIN_CHANGE) {
        c->weak = ui_label_center(p->root, UI_F_SUB, UI_C_TEXT_SECONDARY, 20, UI_W - 48, ui_str(S_PIN_WEAK));
        lv_obj_set_pos(c->weak, 24, UI_TOPBAR_H + 82);
        ui_pin_pad_on_change(c->pad, weak_note);
    }
    texts(p);
}

/* back from the calculation: the present PIN is asked again */
static void pin_shown(ui_page_t *p)
{
    pin_ctx_t *c = p->ctx;
    if (p->arg == UI_PIN_INCOGNITO && !c->busy) ui_pin_pad_clear(c->pad);
}

static void pin_destroy(ui_page_t *p)
{
    pin_ctx_t *c = p->ctx;
    sodium_memzero(c->chosen, sizeof(c->chosen));
}

const ui_page_def_t ui_pg_pin = {
    .name = "pin",
    .build = pin_build,
    .shown = pin_shown,
    .tick = pin_tick,
    .destroy = pin_destroy,
    .ctx_size = sizeof(pin_ctx_t),
};

/* ======================================================================
 * Settings > Lock
 * ====================================================================*/

static void open_pin(lv_event_t *e)
{
    if (!ui_nav_busy()) ui_nav_push(&ui_pg_pin, (intptr_t)lv_event_get_user_data(e), UI_TR_PUSH);
}

static void open_incognito(lv_event_t *e)
{
    (void)e;
    if (!ui_nav_busy()) ui_apps_show(UI_APP_INCOGNITO);
}

static void autolock_picked(lv_event_t *e)
{
    ui_autolock_set(ui_segment_get(lv_event_get_current_target(e)));
    ui_page_t *st = ui_nav_find(&ui_pg_settings);
    if (st) st->dirty = true;
}

static void lock_now(lv_event_t *e)
{
    (void)e;
    ui_lock_now();
}

/* ---- Phone 40: the Standby screen's clock ---- */

#define CLK_W   138         /* three cards, 8 px between */
#define CLK_H   148

static void clock_tapped(lv_event_t *e);
static void cards_fill(lv_obj_t *cards);

static void cards_async(void *cards)
{
    cards_fill(cards);
}

static void clock_frame(lv_obj_t *card, bool on)
{
    lv_obj_set_style_border_color(card, UI_COL(on ? UI_C_ACC : 0x161618), 0);
    lv_obj_set_style_text_color(lv_obj_get_child(card, -1), UI_COL(on ? 0xFFF3C4 : 0xC9C9CE), 0);
}

static void cards_fill(lv_obj_t *cards)
{
    static const ui_str_t name[UI_CLK_WEIGHTS] = { S_CLK_FINE, S_CLK_MEDIUM, S_CLK_BOLD };
    lv_obj_clean(cards);
    for (int i = 0; i < UI_CLK_WEIGHTS; i++) {
        lv_obj_t *c = ui_box(cards);
        lv_obj_set_size(c, CLK_W, CLK_H);
        lv_obj_set_style_radius(c, 18, 0);
        lv_obj_set_style_bg_color(c, lv_color_hex(0x161618), 0);
        lv_obj_set_style_bg_opa(c, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(c, 2, 0);
        lv_obj_set_clickable(c, true);
        lv_obj_add_event_cb(c, clock_tapped, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        lv_obj_t *m = ui_standby_mini(c, (ui_clk_weight_t)i, ui_standby_colour());
        lv_obj_set_pos(m, (CLK_W - 4 - 100) / 2, 18);
        lv_obj_t *l = ui_label(c, &ui_font_inter_500_15, 0xC9C9CE, 18, ui_str(name[i]));
        lv_obj_set_width(l, CLK_W - 4);
        lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_pos(l, 0, CLK_H - 4 - 30);
        clock_frame(c, (ui_clk_weight_t)i == ui_standby_weight());
    }
}

static void clock_tapped(lv_event_t *e)
{
    int w = (int)(intptr_t)lv_event_get_user_data(e);
    ui_standby_weight_set((ui_clk_weight_t)w);
    lv_obj_t *cards = lv_obj_get_parent(lv_event_get_current_target(e));
    for (int i = 0; i < UI_CLK_WEIGHTS; i++) clock_frame(lv_obj_get_child(cards, i), i == w);
}

static void colour_picked(lv_event_t *e)
{
    ui_standby_colour_set((ui_clk_colour_t)ui_segment_get(lv_event_get_current_target(e)));
    lv_obj_t *cards = lv_event_get_user_data(e);
    lv_async_call(cards_async, cards);
}

static void waiting_tapped(lv_event_t *e)
{
    lv_obj_t *sw = lv_event_get_user_data(e);
    bool on = !ui_standby_waiting();
    ui_standby_waiting_set(on);
    ui_switch_set(sw, on);
}

static void clock_section(lv_obj_t *col)
{
    lv_obj_t *cap = ui_cap(col, ui_str(S_CAP_CLOCK));
    lv_obj_set_style_margin_top(cap, 6, 0);
    lv_obj_t *cards = ui_box(col);
    lv_obj_set_size(cards, lv_pct(100), CLK_H);
    lv_obj_set_flex_flow(cards, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(cards, 8, 0);
    cards_fill(cards);
    const char *c[UI_CLK_COLOURS] = { ui_str(S_CLK_GOLD), ui_str(S_CLK_IVORY), ui_str(S_CLK_WHITE) };
    lv_obj_t *seg = ui_segment(col, c, UI_CLK_COLOURS, ui_standby_colour(), colour_picked, cards);
    lv_obj_set_width(seg, lv_pct(100));
    lv_obj_t *card = ui_card(col);
    lv_obj_t *r = ui_card_row(card, &ui_img_lr_unread_44, ui_str(S_WAIT_MSG), ui_str(S_WAIT_MSG_SUB), false, NULL);
    lv_obj_t *sw = ui_switch(r, ui_standby_waiting());
    ui_style_pressable(r, UI_C_LINE);
    lv_obj_set_clickable(r, true);
    lv_obj_add_event_cb(r, waiting_tapped, LV_EVENT_CLICKED, sw);
}

static void lock_build(ui_page_t *p)
{
    sg_lock_kind_t kind = sg_profile_lock_kind();
    ui_topbar(p->root, ui_str(S_SEC_T_LOCK), back, NULL);
    lv_obj_t *col = ui_box(p->root);
    lv_obj_set_pos(col, 0, UI_TOPBAR_H);
    lv_obj_set_size(col, UI_W, UI_H - UI_TOPBAR_H);
    lv_obj_set_style_pad_top(col, 16, 0);
    lv_obj_set_style_pad_hor(col, 24, 0);
    lv_obj_set_style_pad_bottom(col, 24, 0);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(col, 10, 0);
    ui_scroll_ver(col);
    lv_obj_move_background(col);
    ui_nav_rows(p, col);

    lv_obj_t *card = ui_card(col), *sub = NULL;
    lv_obj_t *r;
    if (kind == SG_LOCK_KIND_CALC) {
        /* the calculator is the lock: its settings are the App's */
        r = ui_card_row(card, &ui_img_lr_lock_44, ui_str(S_APP_INCOGNITO), ui_str(S_LOCK_CALC_SUB), true, &sub);
        lv_obj_add_event_cb(r, open_incognito, LV_EVENT_CLICKED, NULL);
    } else {
        r = ui_card_row(card, &ui_img_lr_lock_44, ui_str(S_PIN), ui_str(S_PIN_SUB), false, &sub);
        ui_switch(r, kind == SG_LOCK_KIND_PIN);
        lv_obj_add_event_cb(r, open_pin, LV_EVENT_CLICKED,
                            (void *)(intptr_t)(kind == SG_LOCK_KIND_PIN ? UI_PIN_OFF : UI_PIN_SET));
    }
    lv_label_set_long_mode(sub, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_height(sub, LV_SIZE_CONTENT);
    ui_style_pressable(r, UI_C_LINE);
    if (kind == SG_LOCK_KIND_PIN) {
        r = ui_card_row(card, &ui_img_lr_key_44, ui_str(S_PIN_CHANGE), ui_str(S_PIN_CHANGE_SUB), true, NULL);
        ui_style_pressable(r, UI_C_LINE);
        lv_obj_add_event_cb(r, open_pin, LV_EVENT_CLICKED, (void *)(intptr_t)UI_PIN_CHANGE);
    }
    clock_section(col);
    if (kind != SG_LOCK_KIND_NONE) {
        lv_obj_t *cap = ui_cap(col, ui_str(S_CAP_AUTOLOCK));
        lv_obj_set_style_margin_top(cap, 6, 0);
        const char *labels[UI_AUTOLOCK_COUNT] = { ui_str(S_MIN_1), ui_str(S_MIN_5), ui_str(S_MIN_15) };
        lv_obj_t *seg = ui_segment(col, labels, UI_AUTOLOCK_COUNT, ui_autolock(), autolock_picked, NULL);
        lv_obj_set_width(seg, lv_pct(100));
    }
    lv_obj_t *note = ui_label_center(col, UI_F_SUB, UI_C_TEXT_SECONDARY, 20, UI_W - 48,
                                     ui_str(kind == SG_LOCK_KIND_NONE ? S_LOCK_DARK_NOTE : S_LOCK_KEYS_NOTE));
    lv_obj_set_style_margin_top(note, 2, 0);

    lv_obj_t *plate = ui_plate_outline(col, ui_str(S_LOCK_NOW), lock_now, NULL);
    lv_obj_set_ignore_layout(plate, false);
    lv_obj_set_size(plate, lv_pct(100), 58);
    lv_obj_set_style_margin_top(plate, 8, 0);
    lv_obj_t *row = lv_obj_get_child(plate, 0);
    lv_obj_t *ic = lv_image_create(row);
    lv_image_set_src(ic, &ui_img_lock_gold);
    lv_obj_move_to_index(ic, 0);
}

const ui_page_def_t ui_pg_set_lock = {
    .name = "set_lock",
    .build = lock_build,
};

/** The Settings row "Lock": what locks, and after how long */
void ui_lock_summary(char *out, size_t cap)
{
    sg_lock_kind_t kind = sg_profile_lock_kind();
    if (kind == SG_LOCK_KIND_NONE) snprintf(out, cap, "%s", ui_str(S_SEC_OFF));
    else snprintf(out, cap, ui_str(kind == SG_LOCK_KIND_PIN ? S_LOCK_SUM_PIN : S_LOCK_SUM_CALC),
                  ui_autolock_text(ui_autolock()));
}
