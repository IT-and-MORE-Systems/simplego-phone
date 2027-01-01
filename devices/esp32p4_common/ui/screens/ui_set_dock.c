/**
 * SimpleGo - ui_set_dock.c
 * Phone 40: Settings > GO's "What GO does" and "How GO looks", Settings >
 * Dock (the template and its page), and the list a slot, the double tap or
 * the hold is chosen from. From the approved drawing
 * (.simplego/briefings/phone-40-assets/page.html); only what works is
 * offered.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_screens.h"
#include "ui_dock.h"
#include "ui_apps.h"
#include "widgets/ui_go.h"
#include "sg_profile.h"

#include <stdio.h>
#include <string.h>

#define C_PANEL         0x0F0F11
#define C_PANEL_LINE    0x232327
#define C_CARD          0x161618
#define C_CELL_TEXT     0xE8E2CC
#define C_FREE          0x4A4A50

/* what the pick page chooses */
#define PICK_DOUBLE     0
#define PICK_HOLD       1
#define PICK_SLOT(side, i)  (10 + (side) * UI_DOCK_SLOTS + (i))

static void back(lv_event_t *e)
{
    (void)e;
    ui_nav_pop();
}

static lv_obj_t *column(ui_page_t *p, const char *title)
{
    ui_topbar(p->root, title, back, NULL);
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
    return col;
}

static lv_obj_t *note(lv_obj_t *col, const char *text)
{
    lv_obj_t *n = ui_label(col, UI_F_SUB, UI_C_TEXT_SECONDARY, 20, text);
    lv_obj_set_width(n, lv_pct(100));
    lv_label_set_long_mode(n, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_style_text_align(n, LV_TEXT_ALIGN_CENTER, 0);
    return n;
}

/* a row with a function's ring and icon; f < 0: the given icon image */
static lv_obj_t *fn_row(lv_obj_t *card, ui_dfn_t f, const lv_image_dsc_t *icon, const char *title, const char *sub,
                        bool chevron)
{
    /* every ring of these lists is 44 px, as the given icons are */
    lv_obj_t *r = ui_card_row(card, icon ? icon : f == UI_DFN_FREE ? &ui_img_dk_free_44 : &ui_img_dk_ring_44,
                              title, sub, chevron, NULL);
    const lv_image_dsc_t *ic = icon ? NULL : ui_dfn_icon(f, false, false);
    if (ic) {
        lv_obj_t *box = lv_obj_get_child(r, 0);
        lv_obj_t *im = lv_image_create(box);
        lv_image_set_src(im, ic);
        lv_obj_center(im);
    }
    return r;
}

static void pressable(lv_obj_t *r, lv_event_cb_t cb, void *user)
{
    ui_style_pressable(r, UI_C_LINE);
    lv_obj_set_clickable(r, true);
    lv_obj_add_event_cb(r, cb, LV_EVENT_CLICKED, user);
}

static void open_pick(lv_event_t *e)
{
    if (!ui_nav_busy()) ui_nav_push(&ui_pg_pick_fn, (intptr_t)lv_event_get_user_data(e), UI_TR_PUSH);
}

/* a change on a page that others show too */
static void changed(void)
{
    ui_nav_rebuild_kind(&ui_pg_set_go);
    ui_nav_rebuild_kind(&ui_pg_set_dock);
    ui_nav_rebuild_kind(&ui_pg_dock_cfg);
    ui_nav_rebuild_kind(&ui_pg_settings);
}

/* "Standby: shows the Standby screen" */
static void fn_line(ui_dfn_t f, char *out, size_t cap)
{
    const char *sub = ui_str(ui_dfn_sub(f));
    char first = sub[0];
    if (first >= 'A' && first <= 'Z' && strncmp(sub, "SimpleGo", 8) != 0) first = (char)(first + 32);
    snprintf(out, cap, "%s: %c%s", ui_str(ui_dfn_name(f)), first, sub + 1);
}

/* ======================================================================
 * Settings > GO: what it does, how it looks
 * ====================================================================*/

#define LOOK_W      138
#define LOOK_H      122

static const ui_str_t LOOK_NAME[UI_GO_D_COUNT] = {
    S_LOOK_CLASSIC, S_LOOK_GOLD, S_LOOK_QUIET, S_LOOK_DOUBLE, S_LOOK_LIGHT, S_LOOK_DOTS, S_LOOK_LOGO,
};

static void look_frame(lv_obj_t *tile, bool on)
{
    lv_obj_set_style_border_color(tile, UI_COL(on ? UI_C_ACC : C_CARD), 0);
    lv_obj_t *l = lv_obj_get_child(tile, -1);
    lv_obj_set_style_text_color(l, UI_COL(on ? 0xFFF3C4 : 0xC9C9CE), 0);
}

static void look_tapped(lv_event_t *e)
{
    lv_obj_t *tile = lv_event_get_current_target(e);
    ui_go_design_t d = (ui_go_design_t)(intptr_t)lv_event_get_user_data(e);
    ui_go_design_set(d);
    lv_obj_t *grid = lv_obj_get_parent(tile);
    for (uint32_t i = 0; i < lv_obj_get_child_count(grid); i++)
        look_frame(lv_obj_get_child(grid, (int32_t)i), (ui_go_design_t)i == d);
    ui_nav_rebuild_kind(&ui_pg_settings);
}

static void looks_grid(lv_obj_t *col)
{
    lv_obj_t *grid = ui_box(col);
    lv_obj_set_size(grid, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(grid, LV_FLEX_FLOW_ROW_WRAP);
    /* a row that is not full stands in the middle: the seventh look */
    lv_obj_set_flex_align(grid, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(grid, 8, 0);
    lv_obj_set_style_pad_column(grid, 8, 0);
    ui_overflow(grid, 8);
    for (int i = 0; i < UI_GO_D_COUNT; i++) {
        lv_obj_t *t = ui_box(grid);
        lv_obj_set_size(t, LOOK_W, LOOK_H);
        lv_obj_set_style_radius(t, 18, 0);
        lv_obj_set_style_bg_color(t, UI_COL(C_CARD), 0);
        lv_obj_set_style_bg_opa(t, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(t, 2, 0);
        lv_obj_set_clickable(t, true);
        lv_obj_add_event_cb(t, look_tapped, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        ui_overflow(t, 8);
        lv_obj_t *go = ui_go_face(t, (ui_go_design_t)i, UI_GO_FACE_GO, 66);
        lv_obj_set_pos(go, (LOOK_W - 4 - 66) / 2, 14);
        lv_obj_t *l = ui_label(t, &ui_font_inter_500_15, 0xC9C9CE, 18, ui_str(LOOK_NAME[i]));
        lv_obj_set_width(l, LOOK_W - 4);
        lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_pos(l, 0, 14 + 66 + 12);
        look_frame(t, (ui_go_design_t)i == ui_go_design());
    }
}

void ui_set_go_sections(lv_obj_t *col)
{
    ui_cap(col, ui_str(S_GO_WHAT));
    lv_obj_t *card = ui_card(col);
    lv_obj_t *r = fn_row(card, UI_DFN_FREE, &ui_img_lr_apps_44, ui_str(S_GO_TAP), ui_str(S_GO_TAP_SUB), false);
    lv_obj_t *lk = lv_image_create(r);
    lv_image_set_src(lk, &ui_img_lock_16);
    char t[96];
    ui_dfn_t dt = ui_dock_double_tap_fn();
    if (dt == UI_DFN_FREE) dt = UI_DFN_STANDBY;
    fn_line(dt, t, sizeof(t));
    r = fn_row(card, dt, NULL, ui_str(S_GO_DOUBLE), t, true);
    pressable(r, open_pick, (void *)(intptr_t)PICK_DOUBLE);
    ui_hold_t h = ui_dock_hold();
    if (h == UI_HOLD_CENTRE)
        r = fn_row(card, UI_DFN_FREE, &ui_img_lr_shield_44, ui_str(S_GO_HOLD), ui_str(S_GO_CENTRE), true);
    else
        r = fn_row(card, h == UI_HOLD_STANDBY ? UI_DFN_STANDBY : UI_DFN_DEACTIVATE, NULL, ui_str(S_GO_HOLD),
                   ui_str(ui_dock_hold_name(h)), true);
    pressable(r, open_pick, (void *)(intptr_t)PICK_HOLD);
    lv_obj_t *cap = ui_cap(col, ui_str(S_GO_LOOKS));
    lv_obj_set_style_margin_top(cap, 6, 0);
    looks_grid(col);
}

/* ======================================================================
 * Settings > Dock: the template
 * ====================================================================*/

static void template_tapped(lv_event_t *e)
{
    bool custom = lv_event_get_user_data(e) != NULL;
    if (ui_nav_busy()) return;
    if (ui_dock_custom() != custom) {
        ui_dock_template_set(custom);
        changed();
        ui_nav_rebuild_all();
    } else {
        ui_nav_push(&ui_pg_dock_cfg, 0, UI_TR_PUSH);
    }
}

static void open_cfg(lv_event_t *e)
{
    (void)e;
    if (!ui_nav_busy()) ui_nav_push(&ui_pg_dock_cfg, 0, UI_TR_PUSH);
}

static void tpl_row(lv_obj_t *card, const lv_image_dsc_t *icon, ui_str_t title, ui_str_t sub, bool sel,
                    bool custom)
{
    lv_obj_t *r = fn_row(card, UI_DFN_FREE, icon, ui_str(title), ui_str(sub), !sel);
    if (sel) {
        lv_obj_t *c = lv_image_create(r);
        lv_image_set_src(c, &ui_img_check_gold_14);
    }
    pressable(r, template_tapped, custom ? (void *)1 : NULL);
}

static void dock_build(ui_page_t *p)
{
    lv_obj_t *col = column(p, ui_str(S_SET_DOCK));
    bool custom = ui_dock_custom();
    ui_cap(col, ui_str(S_CAP_TEMPLATE));
    lv_obj_t *card = ui_card(col);
    tpl_row(card, &ui_img_lr_shield_44, S_TPL_SEC, S_TPL_SEC_SUB, !custom, false);
    tpl_row(card, &ui_img_lr_apps_44, S_TPL_CUSTOM, S_TPL_CUSTOM_SUB, custom, true);
    lv_obj_t *cap = ui_cap(col, ui_str(S_CAP_THIS_TPL));
    lv_obj_set_style_margin_top(cap, 6, 0);
    card = ui_card(col);
    char t[64];
    snprintf(t, sizeof(t), ui_str(S_TPL_SETUP), ui_str(custom ? S_TPL_CUSTOM : S_TPL_SEC));
    lv_obj_t *r = fn_row(card, UI_DFN_FREE, custom ? &ui_img_lr_apps_44 : &ui_img_lr_shield_44, t,
                         ui_str(custom ? S_TPL_SETUP_CUSTOM : S_TPL_SETUP_SEC), true);
    pressable(r, open_cfg, NULL);
}

const ui_page_def_t ui_pg_set_dock = {
    .name = "set_dock",
    .build = dock_build,
};

/* ---- the chosen template's page ---- */

static void slot_tapped(lv_event_t *e)
{
    int v = (int)(intptr_t)lv_event_get_user_data(e);
    int side = v / UI_DOCK_SLOTS, i = v % UI_DOCK_SLOTS;
    if (ui_nav_busy()) return;
    if (ui_dock_custom()) {
        ui_nav_push(&ui_pg_pick_fn, PICK_SLOT(side, i), UI_TR_PUSH);
        return;
    }
    /* "Security": the order only */
    ui_dock_slot_next(side, i);
    changed();
    ui_nav_rebuild_all();
}

static void slot_cell(lv_obj_t *row, int side, int i)
{
    ui_dfn_t f = ui_dock_slot(side, i);
    bool free = f == UI_DFN_FREE;
    lv_obj_t *c = ui_box(row);
    lv_obj_set_size(c, 103, 82);
    lv_obj_set_clickable(c, true);
    lv_obj_add_event_cb(c, slot_tapped, LV_EVENT_CLICKED, (void *)(intptr_t)(side * UI_DOCK_SLOTS + i));
    ui_style_pressable(c, UI_C_LINE);
    lv_obj_set_style_radius(c, 12, 0);
    ui_overflow(c, 16);
    lv_obj_t *ring = ui_icon(c, free ? &ui_img_dk_free_50 : &ui_img_dk_ring, 50);
    lv_obj_set_pos(ring, (103 - 50) / 2, 6);
    const lv_image_dsc_t *ic = ui_dfn_icon(f, false, false);
    if (ic) {
        lv_obj_t *im = lv_image_create(ring);
        lv_image_set_src(im, ic);
        lv_obj_center(im);
    }
    lv_obj_t *l = ui_label(c, &ui_font_inter_600_13, free ? C_FREE : C_CELL_TEXT, 16, ui_str(ui_dfn_name(f)));
    lv_obj_set_width(l, 103);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    ui_label_one_line(l);
    lv_obj_set_pos(l, 0, 6 + 50 + 7);
}

static void side_row(lv_obj_t *panel, ui_str_t title, int side)
{
    lv_obj_t *h = ui_label(panel, &ui_font_inter_500_14, UI_C_TEXT_SECONDARY, 18, ui_str(title));
    lv_obj_set_width(h, lv_pct(100));
    lv_obj_set_style_text_align(h, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_t *row = ui_box(panel);
    lv_obj_set_size(row, lv_pct(100), 82);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(row, 2, 0);
    ui_overflow(row, 16);
    for (int i = 0; i < UI_DOCK_SLOTS; i++) slot_cell(row, side, i);
}

static void line_across(lv_obj_t *o, bool bottom)
{
    lv_obj_t *l = ui_box(o);
    lv_obj_set_size(l, 432 - 4 - 12 - 28, 1);
    lv_obj_set_style_bg_color(l, UI_COL(0x26262A), 0);
    lv_obj_set_style_bg_opa(l, LV_OPA_COVER, 0);
    lv_obj_align(l, bottom ? LV_ALIGN_BOTTOM_MID : LV_ALIGN_TOP_MID, 0, 0);
    lv_obj_set_ignore_layout(l, true);
}

static void cfg_build(ui_page_t *p)
{
    bool custom = ui_dock_custom();
    lv_obj_t *col = column(p, ui_str(custom ? S_TPL_CUSTOM : S_TPL_SEC));
    lv_obj_t *panel = ui_box(col);
    lv_obj_set_size(panel, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_style_bg_color(panel, UI_COL(C_PANEL), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(panel, 2, 0);
    lv_obj_set_style_border_color(panel, UI_COL(C_PANEL_LINE), 0);
    lv_obj_set_style_radius(panel, 18, 0);
    lv_obj_set_style_pad_top(panel, 14, 0);
    lv_obj_set_style_pad_bottom(panel, 12, 0);
    lv_obj_set_style_pad_hor(panel, 6, 0);
    lv_obj_set_flex_flow(panel, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(panel, 6, 0);
    ui_overflow(panel, 16);
    side_row(panel, S_LEFT_SIDE, UI_DOCK_LEFT);

    /* the double tap, with GO as it looks */
    lv_obj_t *d = ui_box(panel);
    lv_obj_set_size(d, lv_pct(100), 84);
    lv_obj_set_flex_flow(d, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(d, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(d, 16, 0);
    ui_overflow(d, 44);
    line_across(d, false);
    line_across(d, true);
    lv_obj_t *a = ui_label(d, &ui_font_inter_500_14, UI_C_TEXT_SECONDARY, 18, ui_str(S_GO_DOUBLE));
    lv_obj_set_width(a, 118);
    lv_obj_set_style_text_align(a, LV_TEXT_ALIGN_RIGHT, 0);
    ui_go_face(d, ui_go_design(), UI_GO_FACE_GO, 66);
    ui_dfn_t dt = ui_dock_double_tap_fn();
    lv_obj_t *b = ui_label(d, &ui_font_inter_500_14, UI_C_TEXT_SECONDARY, 18,
                           ui_str(ui_dfn_name(dt == UI_DFN_FREE ? UI_DFN_STANDBY : dt)));
    lv_obj_set_width(b, 118);
    ui_label_one_line(b);
    lv_obj_set_clickable(d, true);
    lv_obj_add_event_cb(d, open_pick, LV_EVENT_CLICKED, (void *)(intptr_t)PICK_DOUBLE);

    side_row(panel, S_RIGHT_SIDE, UI_DOCK_RIGHT);
    note(col, ui_str(custom ? S_TAP_CHOOSE : S_TAP_ORDER));
}

const ui_page_def_t ui_pg_dock_cfg = {
    .name = "dock_cfg",
    .build = cfg_build,
};

/* ======================================================================
 * the list
 * ====================================================================*/

static void pop_later(lv_timer_t *t)
{
    (void)t;
    ui_page_t *top = ui_nav_top();
    if (top && top->def == &ui_pg_pick_fn && !ui_nav_busy()) ui_nav_pop();
}

static void picked(lv_event_t *e)
{
    lv_obj_t *r = lv_event_get_current_target(e);
    int v = (int)(intptr_t)lv_event_get_user_data(e);
    ui_page_t *p = ui_nav_top();
    if (!p || p->def != &ui_pg_pick_fn || ui_nav_busy()) return;
    int what = (int)p->arg;
    if (what == PICK_DOUBLE) ui_dock_double_tap_set((ui_dfn_t)v);
    else if (what == PICK_HOLD) ui_dock_hold_set((ui_hold_t)v);
    else ui_dock_slot_set((what - 10) / UI_DOCK_SLOTS, (what - 10) % UI_DOCK_SLOTS, (ui_dfn_t)v);
    changed();
    /* the check moves here, then back */
    lv_obj_t *card = lv_obj_get_parent(r);
    for (uint32_t i = 0; i < lv_obj_get_child_count(card); i++) {
        lv_obj_t *row = lv_obj_get_child(card, (int32_t)i);
        lv_obj_t *c = lv_obj_get_child(row, -1);
        lv_obj_set_hidden(c, row != r);
    }
    lv_timer_t *t = lv_timer_create(pop_later, ui_ms(160), NULL);
    lv_timer_set_repeat_count(t, 1);
}

static void pick_row(lv_obj_t *card, int value, ui_dfn_t f, const lv_image_dsc_t *icon, const char *title,
                     const char *sub, bool sel)
{
    lv_obj_t *r = fn_row(card, f, icon, title, sub, false);
    lv_obj_t *c = lv_image_create(r);
    lv_image_set_src(c, &ui_img_check_gold_14);
    lv_obj_set_hidden(c, !sel);
    pressable(r, picked, (void *)(intptr_t)value);
}

static void pick_build(ui_page_t *p)
{
    int what = (int)p->arg;
    int side = what >= 10 ? (what - 10) / UI_DOCK_SLOTS : 0, slot = what >= 10 ? (what - 10) % UI_DOCK_SLOTS : 0;
    char title[48];
    if (what == PICK_DOUBLE) snprintf(title, sizeof(title), "%s", ui_str(S_GO_DOUBLE));
    else if (what == PICK_HOLD) snprintf(title, sizeof(title), "%s", ui_str(S_GO_HOLD));
    else snprintf(title, sizeof(title), ui_str(side == UI_DOCK_LEFT ? S_SLOT_LEFT : S_SLOT_RIGHT), (unsigned)(slot + 1));
    lv_obj_t *col = column(p, title);
    lv_obj_t *card = ui_card(col);
    if (what == PICK_HOLD) {
        ui_hold_t h = ui_dock_hold();
        pick_row(card, UI_HOLD_CENTRE, UI_DFN_FREE, &ui_img_lr_shield_44, ui_str(S_GO_CENTRE),
                 ui_str(S_GO_CENTRE_SUB), h == UI_HOLD_CENTRE);
        pick_row(card, UI_HOLD_STANDBY, UI_DFN_STANDBY, NULL, ui_str(S_DK_STANDBY), ui_str(ui_dfn_sub(UI_DFN_STANDBY)),
                 h == UI_HOLD_STANDBY);
        pick_row(card, UI_HOLD_DEACTIVATE, UI_DFN_DEACTIVATE, NULL, ui_str(S_DK_DEACT),
                 ui_str(ui_dfn_sub(UI_DFN_DEACTIVATE)), h == UI_HOLD_DEACTIVATE);
        return;
    }
    static const ui_dfn_t ORDER[] = { UI_DFN_STANDBY, UI_DFN_DEACTIVATE, UI_DFN_MUTE, UI_DFN_NEW_ID, UI_DFN_CHECKIN,
                                      UI_DFN_MEMORY, UI_DFN_COUNT_HINT, UI_DFN_FREE };
    ui_dfn_t cur = what == PICK_DOUBLE ? ui_dock_double_tap_fn() : ui_dock_slot(side, slot);
    for (size_t i = 0; i < sizeof(ORDER) / sizeof(ORDER[0]); i++) {
        ui_dfn_t f = ORDER[i];
        if (!ui_dfn_offered(f) || (what == PICK_DOUBLE && f == UI_DFN_FREE)) continue;
        pick_row(card, f, f, NULL, ui_str(ui_dfn_name(f)), ui_str(ui_dfn_sub(f)), f == cur);
    }
    if (!sg_profile_calc_enabled()) note(col, ui_str(S_HINTS_NOTE));
}

const ui_page_def_t ui_pg_pick_fn = {
    .name = "pick_fn",
    .build = pick_build,
};
