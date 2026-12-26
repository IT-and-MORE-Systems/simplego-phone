/**
 * SimpleGo - ui_safe.c
 * The entropy safe state (sg_entropy.h): the start-up test of the random
 * number source failed twice in a row. The core did not start; this
 * screen is all the device shows until power is removed. No artboard draws
 * it: it is built from the tokens (background, warning, text, secondary
 * text, the type scale) and a Leuchtring icon in the warning tone.
 *
 * Nothing here touches the network, the SD card or the core; the language
 * is read from NVS, English if that fails.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_screens.h"
#include "p4_board.h"

#include "esp_log.h"
#include "esp_lvgl_port.h"

static const char *TAG = "UI_SAFE";

/* text: secondary; warn: in the warning tone (S_COUNT: none). above: over
 * the lock, which is still there right after an unlock, and which gets no
 * touch any more */
static void page(ui_str_t title_id, ui_str_t text_id, ui_str_t warn_id, bool above)
{
    lvgl_port_lock(0);
    ui_lang_load();
    ui_brightness_set(80, false);

    lv_obj_t *scr = lv_screen_active();
    lv_obj_clean(scr);                          /* the boot screen */
    lv_obj_set_style_bg_color(scr, UI_COL(UI_C_BACKGROUND), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(scr, false);

    lv_obj_t *col = ui_box(above ? lv_layer_top() : scr);
    lv_obj_set_style_bg_color(col, UI_COL(UI_C_BACKGROUND), 0);
    lv_obj_set_style_bg_opa(col, LV_OPA_COVER, 0);
    lv_obj_set_clickable(col, true);
    lv_obj_set_size(col, UI_W, UI_H);
    lv_obj_set_pos(col, 0, 0);
    lv_obj_set_style_pad_hor(col, 32, 0);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(col, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(col, 20, 0);
    ui_overflow(col, 32);

    ui_icon(col, &ui_img_lr_warning_72, 100);
    lv_obj_t *title = ui_label_center(col, UI_F_SCREEN, UI_C_TEXT, 30, UI_W - 64, ui_str(title_id));
    lv_obj_set_style_margin_top(title, 4, 0);
    ui_label_center(col, UI_F_BODY, UI_C_TEXT_SECONDARY, 23, UI_W - 64, ui_str(text_id));
    if (warn_id != S_COUNT) ui_label_center(col, UI_F_BODY, UI_C_WARNING, 23, UI_W - 64, ui_str(warn_id));
    p4_board_reveal();

    lvgl_port_unlock();
}

void ui_safe_state_show(void)
{
    page(S_SAFE_TITLE, S_SAFE_TEXT1, S_SAFE_TEXT2, false);
    ESP_LOGW(TAG, "safe state screen shown");
}

/* Phone 38: something is stored and cannot be read now. No name of the
 * device's software and no button: nothing here may delete anything. */
void ui_storage_unreadable_show(void)
{
    page(S_UNREADABLE_TITLE, S_UNREADABLE_TEXT, S_COUNT, true);
    ESP_LOGW(TAG, "storage screen shown");
}
