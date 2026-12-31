/**
 * SimpleGo - smp_own_msg.h
 * Phone 38: the lines of the device's own texts in their chat
 *
 * The outbox (smp_outbox.h) says when a message is stored, sent and done;
 * here is what that means for the chat, the relay and the screen.
 *
 * App Task only.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef SMP_OWN_MSG_H
#define SMP_OWN_MSG_H

#include <stdbool.h>
#include "simplego_core.h"
#include "smp_outbox.h"

/** Once the open profile's contacts are loaded: from here on outbox_put()
 *  may be called. It is quick, the outbox itself is read later. */
void own_msg_start(void);

/** After smp_history_init(): waiting messages a power cut left without a
 *  line in their chat get one. True if a chat changed. */
bool own_msg_lines(void);

/** The chat of slot was loaded into m (n messages): a text that says it
 *  waits and does not lie in the outbox will never go out. It says failed
 *  from now on, on the card and in m. (Older firmware could leave one, and
 *  a record the key store lost.) Phone 38b: a message without a time gets
 *  one, or 0 in m while the clock is not set. */
void own_msg_check(int slot, history_message_t *m, int n);

/** Phone 38b: a text the outbox refused, written at `written`: a line that
 *  says failed. False: the line is not on the card, the text is kept. id:
 *  "" at the first try, then the line's name (OUTBOX_ID_MAX bytes); a try
 *  that failed half-way may have left the line, it is looked for first. */
bool own_msg_refused(int slot, const char *text, const outbox_extra_t *x, int64_t written, char *id);

/** Phone 38b, once per turn: when the clock is set, the messages that were
 *  written before get their time. True: a chat's times changed (also by
 *  another function here since the last call). */
bool own_msg_clock(void);

/** The line msg_id of slot, if it has no time, gets ts (one that is none:
 *  what its own stamp says now). ESP_ERR_NOT_FOUND: there is no such line. */
esp_err_t own_msg_time(int slot, const char *msg_id, int64_t ts);

/** The line msg_id of slot has no time, and nothing else keeps it: it gets
 *  one from own_msg_clock(). False: not noted. */
bool own_msg_later(int slot, const char *msg_id);

#endif /* SMP_OWN_MSG_H */
