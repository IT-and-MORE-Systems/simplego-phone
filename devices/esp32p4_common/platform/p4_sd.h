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
/** The switch in the card's supply (P4_PIN_SD_PWR) driven to "on", on a board
 *  that has one (Phone 38b). */
void p4_sd_power_on(void);
void p4_sd_unmount(void);
sg_sd_state_t p4_sd_state(void);
void p4_sd_check(void);

#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
#include "sd_protocol_types.h"
/** Test builds: the "sd ..." and "c6 ..." console lines (p4_sdtest.c).
 *  False: not one of them. */
bool p4_sdtest_line(const char *line);
/** At the start: what the last cut hit; a C6 that is to stay in reset. */
void p4_sdtest_boot(void);
/** Around each write to the card; false: it is to fail. */
bool p4_sdtest_write_begin(void);
void p4_sdtest_write_end(void);
/* a write command made to fail as on a CRC error on the way ("sd stuck") */
bool p4_sdtest_stuck(int slot, sdmmc_command_t *cmd);
#endif

#endif /* P4_SD_H */
