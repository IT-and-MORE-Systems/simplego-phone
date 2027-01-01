/**
 * SimpleGo - ui_note.c
 * Apps 19: an App's notes (ui_note.h)
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_note.h"

#include "../screens/ui_app_page.h"
#include "../screens/ui_standby.h"
#include "../theme/ui_theme.h"
#include "../ui_main.h"
#include "../ui_nav.h"
#include "../ui_strings.h"
#include "ui_fonts.h"
#include "sg_profile.h"

#include <stdio.h>
#include <string.h>
#include "esp_attr.h"
#include "esp_log.h"
#include "sodium.h"

static const char *TAG = "UI_NOTE";

#define NOTES       4           /* Apps that can have one waiting */
#define SHOW_MS     8000
#define CARD_Y      (UI_TOPBAR_H - 8)
#define SLIDE_MS    260

typedef struct {
    char app[48], name[24], text[160];
    const lv_image_dsc_t *icon;
    bool urgent;
    int n;                      /* how many of this App's came since the last one was read */
} note_t;

static EXT_RAM_BSS_ATTR note_t s_wait[NOTES];     /* PSRAM: as little internal RAM as can be */
static int s_n;
static lv_obj_t *s_card;
static char s_card_app[48];
static EXT_RAM_BSS_ATTR note_t s_read;             /* what the card says, until it was read or its time is over */
static lv_timer_t *s_timer;

static void card_y(void *o, int32_t y) { lv_obj_set_style_translate_y(o, y, 0); }

static void card_drop(void)
{
    if (s_card) {
        lv_anim_delete(s_card, NULL);
        lv_obj_delete(s_card);
    }
    s_card = NULL;
    sodium_memzero(s_card_app, sizeof(s_card_app));
    sodium_memzero(&s_read, sizeof(s_read));
    if (s_timer) lv_timer_pause(s_timer);
}

static void gone_up(lv_anim_t *a)
{
    if (a->var == s_card) card_drop();
}

static void slide(int32_t from, int32_t to, lv_anim_completed_cb_t done)
{
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, s_card);
    lv_anim_set_exec_cb(&a, card_y);
    lv_anim_set_values(&a, from, to);
    lv_anim_set_duration(&a, SLIDE_MS);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_set_completed_cb(&a, done);
    lv_anim_start(&a);
}

static void time_up(lv_timer_t *t)
{
    lv_timer_pause(t);
    if (s_card) slide(0, -200, gone_up);
}

static void open_async(void *arg)
{
    (void)arg;
    char id[48];
    memcpy(id, s_card_app, sizeof(id));
    card_drop();
    if (id[0] && ui_lock_is_open()) ui_app_page_open(id);
}

static void tapped(lv_event_t *e)
{
    (void)e;
    lv_async_call(open_async, NULL);
}

static void card_show(const note_t *n)
{
    bool there = s_card != NULL;            /* another word on a card that shows: it stays where it is, or a tap would miss it */
    char t_all[200];
    snprintf(t_all, sizeof(t_all), "%s", n->text);
    if (n->n > 1) {
        size_t l = strlen(t_all);
        t_all[l++] = '\n';
        snprintf(t_all + l, sizeof(t_all) - l, ui_str(S_NOTE_MORE), n->n - 1);
    }
    card_drop();
    s_card = ui_box(lv_layer_top());
    lv_obj_set_pos(s_card, 16, CARD_Y);
    lv_obj_set_size(s_card, UI_W - 32, LV_SIZE_CONTENT);
    lv_obj_set_style_pad_all(s_card, 16, 0);
    lv_obj_set_style_pad_column(s_card, 14, 0);
    lv_obj_set_style_radius(s_card, 18, 0);
    lv_obj_set_style_bg_color(s_card, UI_COL(UI_C_SURFACE), 0);
    lv_obj_set_style_bg_opa(s_card, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_card, 1, 0);
    lv_obj_set_style_border_color(s_card, UI_COL(UI_C_ACC_BORDER), 0);
    lv_obj_set_flex_flow(s_card, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(s_card, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_clickable(s_card, true);
    lv_obj_add_event_cb(s_card, tapped, LV_EVENT_CLICKED, NULL);
    if (n->icon) lv_obj_set_clickable(ui_icon(s_card, n->icon, 28), false);
    lv_obj_t *c = ui_box(s_card);
    lv_obj_set_flex_grow(c, 1);
    lv_obj_set_height(c, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(c, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(c, 2, 0);
    lv_obj_set_clickable(c, false);
    ui_label(c, UI_F_LABEL, UI_C_TEXT, 20, n->name);
    lv_obj_t *t = ui_label(c, UI_F_SUB, UI_C_TEXT_SECONDARY, 20, t_all);
    sodium_memzero(t_all, sizeof(t_all));
    lv_obj_set_width(t, lv_pct(100));
    lv_label_set_long_mode(t, LV_LABEL_LONG_MODE_WRAP);
    memcpy(s_card_app, n->app, sizeof(s_card_app));
    s_read = *n;
    if (!s_timer) s_timer = lv_timer_create(time_up, SHOW_MS, NULL);
    lv_timer_reset(s_timer);
    lv_timer_resume(s_timer);
    if (!there) slide(-200, 0, NULL);
}

void ui_note_app(const char *app_id, const char *name, const lv_image_dsc_t *icon, const char *text, bool urgent)
{
    if (!app_id || !text || !text[0] || ui_lock_profile_goes()) return;
    int i = 0;
    while (i < s_n && strcmp(s_wait[i].app, app_id) != 0) i++;
    if (i == s_n) {
        if (s_n == NOTES) return;
        memset(&s_wait[s_n++], 0, sizeof(s_wait[0]));
        /* its card shows and nobody has read it: the two are one */
        if (s_card && strcmp(s_read.app, app_id) == 0) s_wait[i] = s_read;
    }
    note_t *n = &s_wait[i];
    n->n++;
    snprintf(n->app, sizeof(n->app), "%s", app_id);
    snprintf(n->name, sizeof(n->name), "%s", name ? name : "");
    if (urgent || !n->urgent) snprintf(n->text, sizeof(n->text), "%s", text);
    n->urgent = n->urgent || urgent;
    n->icon = icon;
    if (ui_lock_is_open()) {
        ui_note_opened();
        return;
    }
    /* behind the calculator nothing may show that there is more than it */
    bool may = ui_lock_standby_on() && sg_profile_lock_kind() != SG_LOCK_KIND_CALC;
    ESP_LOGI(TAG, "a note of an App waits%s", may ? ", the Standby screen says so" : "");
    if (may) ui_standby_remind(true);
}

void ui_note_opened(void)
{
    if (s_n == 0) return;
    int all = 0, at = 0;
    for (int i = s_n - 1; i >= 0; i--) {
        all += s_wait[i].n;
        if (s_wait[i].urgent || !s_wait[at].urgent) at = i;
    }
    note_t n = s_wait[at];
    n.n = all;                  /* several as one */
    sodium_memzero(s_wait, sizeof(s_wait));
    s_n = 0;
    card_show(&n);
    sodium_memzero(&n, sizeof(n));
    ESP_LOGI(TAG, "a note of an App shown (%d)", all);
}

void ui_note_cover(void)
{
    /* the lock came before its time was over: it waits again */
    if (s_card && s_read.app[0] && s_n < NOTES) {
        s_wait[s_n++] = s_read;
    }
    card_drop();
}

bool ui_note_waiting(void)
{
    return s_n > 0;
}

void ui_note_wipe(const char *app_id)
{
    for (int i = s_n - 1; i >= 0; i--) {
        if (app_id && strcmp(s_wait[i].app, app_id) != 0) continue;
        memmove(&s_wait[i], &s_wait[i + 1], (size_t)(s_n - 1 - i) * sizeof(s_wait[0]));
        sodium_memzero(&s_wait[--s_n], sizeof(s_wait[0]));
    }
    if (!app_id || strcmp(s_card_app, app_id) == 0) card_drop();
}

bool ui_note_shown(void)
{
    return s_card != NULL;
}
