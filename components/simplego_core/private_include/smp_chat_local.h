/**
 * SimpleGo - smp_chat_local.h
 * Phone 23c: chat functions that stay on the device - mark a chat as
 * unread, clear its history, the connection's security code and the
 * verified mark (the public side is in simplego_core.h, "LOCAL CHAT
 * FUNCTIONS").
 *
 * Nothing here is sent to the contact. The request functions may be called
 * from any task; the App Task does the work (SD card, NVS, the ratchet)
 * once per turn, also without a relay connection.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef SMP_CHAT_LOCAL_H
#define SMP_CHAT_LOCAL_H

#include <stdbool.h>

/** App Task, once per turn: the queued requests. True if a chat's summary
 *  changed (the caller tells the UI: SG_EVT_CHATS_CHANGED). */
bool chat_local_process(void);

/** After a start, before the chats show: a "clear history" that a power cut
 *  stopped is done as a whole (Phone 38). App Task or main task. */
void chat_local_finish(void);

/** The contact of slot goes, with all of it: nothing of a clearing is left
 *  to do for whoever comes into the slot next. */
void chat_local_forget(int slot);

/** The core stops (a profile lock): what is queued is dropped, the security
 *  code result is wiped. */
void chat_local_drop(void);

#endif /* SMP_CHAT_LOCAL_H */
