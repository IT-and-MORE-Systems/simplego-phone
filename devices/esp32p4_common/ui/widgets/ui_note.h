/**
 * SimpleGo - ui_note.h
 * Apps 19: what an App has to say while nobody looks at it.
 *
 * The rule: never louder than a message of the same profile, and never more
 * than the lock allows.
 *  - The profile is open: a card at the top with the App's words; a tap opens
 *    the App. No tone. It goes by itself.
 *  - The Standby screen (no calculator in front): the light comes on and the
 *    screen says "Reminder", without the App's name, its words or a time.
 *  - The calculator in front, or no profile open: nothing at all.
 * What nobody could read is shown when the profile is in front again, several
 * as one card. Notes live in RAM and go with the profile.
 *
 * LVGL task, or under its lock.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef UI_NOTE_H
#define UI_NOTE_H

#include <stdbool.h>
#include "lvgl.h"

/** An App's words (one or two lines). Together with one of the same App that
 *  is still waiting or showing it is one card: the words of the later one, but
 *  never in place of an urgent one (something ends soon), and how many there are. */
void ui_note_app(const char *app_id, const char *name, const lv_image_dsc_t *icon, const char *text, bool urgent);

/** The profile is in front again (ui_lock.c): what waited */
void ui_note_opened(void);

/** A lock comes: the card goes at once */
void ui_note_cover(void);

/** Notes that wait behind the Standby screen: it says "Reminder" */
bool ui_note_waiting(void);

/** The lock's teardown, or the App is gone (id; NULL: all): nothing of a note stays */
void ui_note_wipe(const char *app_id);

/** A card shows now (tests) */
bool ui_note_shown(void);

#endif /* UI_NOTE_H */
