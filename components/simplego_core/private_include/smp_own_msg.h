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

/** The open profile's outbox, before anything is sent. */
void own_msg_start(void);

/** After smp_history_init(): waiting messages a power cut left without a
 *  line in their chat get one. True if a chat changed. */
bool own_msg_lines(void);

/** The chat of slot was loaded into m (n messages): a text that says it
 *  waits and does not lie in the outbox will never go out. It says failed
 *  from now on, on the card and in m. (Older firmware could leave one, and
 *  a record the key store lost.) */
void own_msg_check(int slot, history_message_t *m, int n);

#endif /* SMP_OWN_MSG_H */
