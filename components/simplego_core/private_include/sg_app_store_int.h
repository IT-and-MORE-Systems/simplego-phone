/**
 * SimpleGo - sg_app_store_int.h
 * Apps 19: the core's side of sg_app_store.h.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef SG_APP_STORE_INT_H
#define SG_APP_STORE_INT_H

#include <stdbool.h>
#include <stdint.h>

/** The 8.3 names of the Apps' files into out, at most cap; the count, or -1
 *  while the list of them does not read (sg_profile.c's cleanup) */
int sg_app_store_own_files(char (*out)[13], int cap);

/** The core goes (simplego_core_reset): no call begins any more, and the ones
 *  that run have ended. False: not within ms. The reset of the core's static
 *  state opens it again. */
bool sg_app_store_end(uint32_t ms);

#endif /* SG_APP_STORE_INT_H */
