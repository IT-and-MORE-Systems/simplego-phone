/**
 * SimpleGo - sg_stamp.h
 * When an own message, a file or a note was written, also while the clock
 * is not set (Phone 38b)
 *
 * A stamp is Unix time (s) once the clock is set. Before that it is the
 * running time of this start of the chip, in seconds: always far below
 * SG_STAMP_CLOCK, so the number itself says "clock not set". With it goes
 * the number of the start it counts from. When the clock is set, the true
 * time of what this start wrote is known; what an earlier start wrote gets
 * the time at which it is corrected.
 *
 * Firmware before Phone 38b wrote time(NULL) in the same place, also some
 * seconds after 1970, so it reads the new stamps as it read its own.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef SG_STAMP_H
#define SG_STAMP_H

#include <stdbool.h>
#include <stdint.h>

#define SG_STAMP_CLOCK 1700000000       /* 2023-11-14: older than any time of this device */

/** ts was written while the clock was not set (0: there is no time at all) */
static inline bool sg_stamp_unset(int64_t ts) { return ts < SG_STAMP_CLOCK; }

/** Now: Unix time, or the running time of this start (at least 1). */
int64_t sg_stamp_now(void);

/** The number of this start of the chip, 1 to 0xffffff. A lock of the
 *  profile without a restart keeps it. */
uint32_t sg_stamp_start(void);

/** A new number for a run of the core in this start: the start's number in
 *  the upper 24 bits (sg_stamp_start_of), another one after each lock. */
uint32_t sg_stamp_session(void);
static inline uint32_t sg_stamp_start_of(uint32_t session) { return session >> 8; }

/** The time for a stamp of start number `start` (0: not known). While the
 *  clock is not set, and for one that is a time already: ts itself. */
int64_t sg_stamp_real(int64_t ts, uint32_t start);

/** The wall clock (Unix s) if it is set (sg_time.h), else 0 (smp_tasks.c). */
int64_t sg_wall_now(void);

#ifndef ESP_PLATFORM
/* host tests: the chip's start */
extern uint32_t sg_stamp_host_start, sg_stamp_host_runs;
#endif

#endif /* SG_STAMP_H */
