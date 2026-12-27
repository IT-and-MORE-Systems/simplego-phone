/**
 * SimpleGo - p4_sd.h
 * The memory card of the ESP32-P4 boards: set up at the start, and set up
 * again without a restart when it was pulled or stopped answering.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef P4_SD_H
#define P4_SD_H

#include <stdbool.h>
#include <stdint.h>
#include "sg_platform.h"

/* sg_platform_t (sg_platform.h): sd_mount, sd_unmount, sd_state, sd_check */
int p4_sd_mount(void);
void p4_sd_unmount(void);
sg_sd_state_t p4_sd_state(void);
void p4_sd_check(void);

#endif /* P4_SD_H */
