/**
 * SimpleGo - smp_typed.h
 * Phone 38b: a typed text is in the key store within some 10 ms
 *
 * simplego_core_send_msg (simplego_core.h) copies the text and fixes the
 * contact and the time. A task that does nothing else stores it in the
 * outbox (outbox_put): the App Task may be connecting or sending for
 * seconds, and a power cut would lose a text that waits for it in the RAM.
 * The App Task then writes its line in the chat and sends it.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef SMP_TYPED_H
#define SMP_TYPED_H

#include <stdbool.h>
#include "freertos/FreeRTOS.h"

/** The main task, after the outbox was loaded and before a chat can be
 *  opened: the storing task begins. Without it (no memory) typed_app()
 *  stores. */
void typed_start(void);

/** App Task, once per turn: the lines of the refused texts, then what was
 *  stored gets its line and goes out (outbox_typed). */
void typed_app(bool offline);

/** App Task, as it ends (a lock): every text typed until now is stored, and
 *  the storing task is gone. From then on none is taken. */
void typed_stop(void);

/** The core stops: the queues go. False: the storing
 *  task still runs, nothing of the profile may be wiped under it. */
bool typed_free(void);

/** Store the next text, waiting up to wait for one. False: there was none,
 *  or typed_stop() asked for the end. (The task, and the power cut test.) */
bool typed_step(TickType_t wait);

#endif /* SMP_TYPED_H */
