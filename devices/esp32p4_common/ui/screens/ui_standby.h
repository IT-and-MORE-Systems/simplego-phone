/**
 * SimpleGo - ui_standby.h
 * Phone 40: the Standby screen, the lock's picture where no calculator is
 * installed (it takes the place of the dark screen and of the PIN entry
 * of Phone 37): the hours and minutes large, one below the other, the date,
 * how many messages wait, GO. With a PIN a tap or a pull upwards leads to
 * the PIN page, which grows out of it (the clock becomes one small line at
 * the top, the pad comes from below); without one, to the messenger. After
 * 30 s without a touch the backlight goes off; a touch brings it back and
 * opens nothing.
 *
 * What the screen does is here; the lock itself (its states, the PIN check,
 * the profile) stays in ui_lock.c. LVGL task only.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef UI_STANDBY_H
#define UI_STANDBY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "lvgl.h"
#include "widgets/ui_pin_pad.h"

/** The screen goes dark after this long without a touch */
#define UI_STANDBY_DARK_MS  30000

/* ---- the clock's settings (Settings > Lock; the device's, NVS "p4ui") ---- */

typedef enum { UI_CLK_FINE = 0, UI_CLK_MEDIUM, UI_CLK_BOLD, UI_CLK_WEIGHTS } ui_clk_weight_t;
typedef enum { UI_CLK_GOLD = 0, UI_CLK_IVORY, UI_CLK_WHITE, UI_CLK_COLOURS } ui_clk_colour_t;

ui_clk_weight_t ui_standby_weight(void);
ui_clk_colour_t ui_standby_colour(void);
bool ui_standby_waiting(void);              /* "Waiting messages" on */
void ui_standby_weight_set(ui_clk_weight_t w);
void ui_standby_colour_set(ui_clk_colour_t c);
void ui_standby_waiting_set(bool on);

/** At boot (LVGL task): the settings, the fonts, and from then on the rows
 *  of the present minute kept ready for a lock */
void ui_standby_init(void);

/** The present time's two rows small (50 px), for a card of Settings */
lv_obj_t *ui_standby_mini(lv_obj_t *parent, ui_clk_weight_t w, ui_clk_colour_t c);

/* ---- the screen ---- */

typedef struct {
    bool pin;               /* a tap or a pull upwards leads to the PIN page */
    bool deactivated;       /* no profile open: GO grey, no messages */
    int unread;             /* messages waiting */
    ui_pin_cb_t pin_ok;     /* a PIN was entered (the pad is disabled by the
                             * caller while it is checked) */
    void (*open)(void);     /* without a PIN: opening was asked for */
    /* without a PIN, the open slide under the finger (the profile is open):
     * false: not now */
    bool (*drag_begin)(void);
    void (*drag_release)(bool open);
} ui_sb_cfg_t;

/** Build it on the top layer (hidden pages below) */
lv_obj_t *ui_standby_show(const ui_sb_cfg_t *cfg);
void ui_standby_drop(void);
lv_obj_t *ui_standby_obj(void);             /* NULL: not there */
/** The PIN page's pad (NULL without a PIN) */
lv_obj_t *ui_standby_pad(void);
void ui_standby_unread(int n);
/** Apps 19: an App has something to say (ui_note.h): the light comes on and the
 *  screen says "Reminder" until it goes; whose and what about is not said */
void ui_standby_remind(bool on);
/** A drag of the open slide went back: the screen is there again */
void ui_standby_restored(void);
/** Tests: the PIN page at once (on) or the clock (off); false: no PIN */
bool ui_standby_page(bool pin_page);
/** Tests: the backlight off now, as after 30 s; false: not shown */
bool ui_standby_darken(void);
/** Tests: one line about what is shown */
void ui_standby_state(char *out, size_t cap);

#endif /* UI_STANDBY_H */
