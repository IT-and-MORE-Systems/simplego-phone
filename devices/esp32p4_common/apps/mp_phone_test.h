/**
 * SimpleGo - mp_phone_test.h
 * Test builds only (Apps 19): what mp_phone.c asks its test console
 * (mp_phone_test.c). Nothing of this is in any other image.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef MP_PHONE_TEST_H
#define MP_PHONE_TEST_H

#include <stdbool.h>
#include <stdint.h>
#include "sdkconfig.h"

#define MP_PHONE_TEST (CONFIG_SIMPLEGO_APP_MONEYPENNY && CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE)

/** The console's "mp ...", "aes". False: not one of these lines. */
bool mp_phone_test_line(const char *line);

#if MP_PHONE_TEST
typedef enum { MPT_STORE = 0, MPT_HTTP } mpt_call_t;
/** A call of the worker begins (before) or has come back: the chip may be
 *  reset here, as if the battery had gone. */
void mp_phone_test_call(mpt_call_t what, bool before);
/** The worker found nothing to do */
void mp_phone_test_idle(void);
/** Added to the App's clock */
int64_t mp_phone_test_clock(void);
#else
#define mp_phone_test_call(what, before) ((void)0)
#define mp_phone_test_idle() ((void)0)
#define mp_phone_test_clock() ((int64_t)0)
#endif

#endif /* MP_PHONE_TEST_H */
