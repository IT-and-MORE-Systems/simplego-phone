/**
 * SimpleGo - ui_app_page.h
 * Apps 16: an App's own page (hook SG_HOOK_PAGE).
 *
 * The page is a full screen with the App's parent of 480 x 708 px above the
 * host's Dock. The host brings the transition (the Dock stays where it is),
 * the status bar and the Dock itself, and what an open App may ask of it
 * (sg_app_page_host_t): the keyboard, its settings, the signal's power
 * requests and the whole screen as a lamp.
 *
 * Everything here is on the LVGL task.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef UI_APP_PAGE_H
#define UI_APP_PAGE_H

#include <stdbool.h>
#include "sg_app.h"
#include "ui_nav.h"

extern const ui_page_def_t ui_pg_app;

/** The App has a page hook registered (it is active) */
bool ui_app_page_offered(const char *id);

/** Open the App's page; false: the App has none now */
bool ui_app_page_open(const char *id);

/** The App's page is in front */
bool ui_app_page_shown(const char *id);
/** An App's page, whichever, is in front */
bool ui_app_page_in_front(void);

/** A page whose App lost its hook (Deactivate, Remove) goes */
void ui_app_page_sync(void);

typedef enum {
    UI_APP_LOCK_NONE = 0,       /* no App page was open */
    UI_APP_LOCK_CLOSED,         /* it went */
    UI_APP_LOCK_LAMP,           /* it went and was a lamp: the backlight stays
                                 * off until the lock has drawn its picture */
} ui_app_lock_t;

/** A lock: the page goes at once, the App hears it first, and nothing of it
 *  stays */
ui_app_lock_t ui_app_page_lock(void);

/** The screen is a lamp now, or the Dock is out of its place for one (no
 *  status bar, no background behind the dock) */
bool ui_app_page_full(void);

/** GO's events for the page on top; true: the press was the App's */
bool ui_app_page_go(sg_app_go_t ev);
/** GO's hold belongs to the page on top */
bool ui_app_page_hold_claimed(void);

/** Test builds: the light's switches since the last lamp, logged */
void ui_app_page_light_report(void);

#endif /* UI_APP_PAGE_H */
