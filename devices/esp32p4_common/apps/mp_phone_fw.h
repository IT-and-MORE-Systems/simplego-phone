/**
 * SimpleGo - mp_phone_fw.h
 * Apps 19: the firmware's side of Moneypenny's host (mp_phone.c). Without the
 * App in the image these do nothing.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef MP_PHONE_FW_H
#define MP_PHONE_FW_H

#include <stdbool.h>
#include <stdint.h>
#include "sdkconfig.h"

/** A profile is open, its Apps are about to start */
void mp_phone_open(void);
/** The first moment of a lock: every call of the App fails from here on */
void mp_phone_closing(void);
/** After the Apps heard of the lock, before the core takes its memory down:
 *  the worker is out of every call. False: not within ms. */
bool mp_phone_quiet(uint32_t ms);
/** The App's words for the host by their key, NULL: none of its keys */
const char *mp_phone_text(const char *key);

#endif /* MP_PHONE_FW_H */
