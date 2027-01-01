/**
 * SimpleGo - ui_dock.h
 * Phone 19: what the Dock and GO do, and the settings that go with them
 * (Settings > GO, Settings > Dock).
 *
 * Phone 40: the eight slots of the two sides and GO's double tap are the
 * App host's keys (sg_apphost.h: dock.package, dock.right.1 to 4,
 * dock.left.1 to 4, dock.double_tap, one sealed record). Each side's handle
 * runs the function of its chosen slot; a tile in the opened Dock chooses
 * it, held 2 s it explains it. The template "Security" is the ready
 * assignment (its slots only change places), "Custom" leaves every slot
 * free to choose. The chosen slots, GO's hold, the Memory or Count hint and
 * the status bar are a record of the open profile (sealed, wiped with it).
 * Mute is not stored: it is the network off until it is switched on again
 * (or a Deactivated lock, after which the phone connects again).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef UI_DOCK_PREFS_H
#define UI_DOCK_PREFS_H

#include <stdbool.h>
#include "lvgl.h"
#include "ui_strings.h"
#include "sg_app.h"

#define UI_DOCK_SLOTS   4

enum { UI_DOCK_LEFT = 0, UI_DOCK_RIGHT = 1 };

/** The functions a slot, the double tap or GO's hold can have */
typedef enum {
    UI_DFN_FREE = 0,
    UI_DFN_STANDBY,         /* "host/standby" (and "host/lock") */
    UI_DFN_DEACTIVATE,      /* "host/deactivate" */
    UI_DFN_MUTE,            /* "host/mute" */
    UI_DFN_MEMORY,          /* "simplego.incognito/memory_hint" */
    UI_DFN_COUNT_HINT,      /* "simplego.incognito/count_hint" */
    UI_DFN_NEW_ID,          /* "host/new_identity" */
    UI_DFN_CHECKIN,         /* "simplego.moneypenny/checkin" (Apps 19) */
    UI_DFN_N,
} ui_dfn_t;

/** The hint the calculator shows on standby while messages wait */
typedef enum {
    UI_HINT_NONE = 0,
    UI_HINT_MEMORY,     /* "M" */
    UI_HINT_COUNT,      /* "( 3" */
} ui_hint_t;

/** What a lock without a named kind does (auto-lock, Lock now): as GO's
 *  double tap, as long as that is Standby or Deactivated */
typedef enum {
    UI_LOCK_STANDBY = 0,
    UI_LOCK_DEACTIVATED,
} ui_lock_kind_t;

/** GO's hold on the chat list */
typedef enum {
    UI_HOLD_CENTRE = 0,     /* the security centre */
    UI_HOLD_STANDBY,
    UI_HOLD_DEACTIVATE,
    UI_HOLD_N,
} ui_hold_t;

/** The open profile's record (after the profile opened; defaults before) */
void ui_dock_load(void);

/* ---- the functions ---- */

/** Offered now (its App installed and active) */
bool ui_dfn_offered(ui_dfn_t f);
ui_str_t ui_dfn_name(ui_dfn_t f);
ui_str_t ui_dfn_sub(ui_dfn_t f);
/** The Dock's icon of a function; dark: on a chosen tile; on: switched on
 *  (mute); NULL for a free slot */
const lv_image_dsc_t *ui_dfn_icon(ui_dfn_t f, bool dark, bool on);
void ui_dfn_run(ui_dfn_t f);

/* ---- the Dock ---- */

ui_dfn_t ui_dock_slot(int side, int i);
/** Put f into the slot (Custom); false: not allowed */
bool ui_dock_slot_set(int side, int i, ui_dfn_t f);
/** Change places with the next slot of the side (Security) */
void ui_dock_slot_next(int side, int i);
/** The slot the side's handle shows, -1: every slot is free */
int ui_dock_chosen(int side);
void ui_dock_choose(int side, int i);
ui_dfn_t ui_dock_handle(int side);
/** A tap on a handle: its function runs */
void ui_dock_tap(int side);
/** The handle's function is switched on (mute on, or its hint chosen) */
bool ui_dock_handle_on(int side);

bool ui_dock_custom(void);
/** "Security": the ready assignment again; "Custom": the slots as they are */
void ui_dock_template_set(bool custom);

/* ---- GO ---- */

ui_dfn_t ui_dock_double_tap_fn(void);
void ui_dock_double_tap_set(ui_dfn_t f);
ui_hold_t ui_dock_hold(void);
void ui_dock_hold_set(ui_hold_t h);
ui_str_t ui_dock_hold_name(ui_hold_t h);

/* ---- an App's usual places (asked after "Get", sg_pkg_proposal_t) ---- */

/** Take them: its double tap, and on each side it names its own functions
 *  added after what the side holds (four at most) */
void ui_dock_places(const char *app_id, const sg_pkg_proposal_t *p);

ui_hint_t ui_dock_hint(void);
void ui_dock_hint_set(ui_hint_t h);

ui_lock_kind_t ui_dock_lock_kind(void);

/** Settings > GO > Connection status: the status bar above the Dock */
bool ui_dock_status_bar(void);
void ui_dock_status_bar_set(bool on);

/** Mute: the network off (true) or on again; the Wi-Fi is switched on the
 *  UI worker. The handle and GO show it at once. */
bool ui_dock_muted(void);
void ui_dock_mute_set(bool on);
/** After a Deactivated lock the phone connects again: mute is off */
void ui_dock_mute_forget(void);
/** Apps 16: a signal holds the Wi-Fi off (mute stays as the user set it) */
void ui_dock_wifi_hold(bool on);

/** After the Apps resumed (p4_apps_open): the keys loaded (made from the
 *  defaults at the first start), an older record carried over */
void ui_dock_keys_load(void);
/** Tests: the record as an older image left it, carried over at the next
 *  start */
void ui_dock_test_uncarried(void);
/** GO's double tap: the function dock.double_tap names */
void ui_dock_double_tap(void);
/** The quick functions behind the tokens (LVGL task) */
void ui_dock_quick_lock(void);
void ui_dock_quick_mute(void);
void ui_dock_quick_hint(ui_hint_t h);

#endif /* UI_DOCK_PREFS_H */
