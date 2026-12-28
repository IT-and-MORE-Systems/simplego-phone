/**
 * SimpleGo - sg_stamp.c
 * Phone 38b: when something was written, also without a clock (sg_stamp.h)
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "sg_stamp.h"

#include "esp_timer.h"

#ifdef ESP_PLATFORM
#include "esp_attr.h"
#include "esp_random.h"

/* In RTC memory: a lock puts the core's static state back (sg_mem.h), but
 * the start is still the same one. Its content after a loss of power is any
 * number, which is as good. */
static RTC_NOINIT_ATTR uint32_t s_start, s_runs;

__attribute__((constructor))
static void start_begins(void)
{
    s_start += esp_random() | 1u;
}
#else
#define s_start sg_stamp_host_start
#define s_runs  sg_stamp_host_runs
#endif

uint32_t sg_stamp_start(void)
{
    uint32_t n = s_start & 0xffffffu;
    return n ? n : 1;
}

uint32_t sg_stamp_session(void)
{
    s_runs++;
    return sg_stamp_start() << 8 | (s_runs & 0xffu);
}

static int64_t running(void)
{
    return esp_timer_get_time() / 1000000 + 1;
}

int64_t sg_stamp_now(void)
{
    int64_t w = sg_wall_now();
    return w > 0 ? w : running();
}

int64_t sg_stamp_real(int64_t ts, uint32_t start)
{
    int64_t w = sg_wall_now(), run = running();
    if (!sg_stamp_unset(ts) || w <= 0) return ts;
    return start == sg_stamp_start() && ts > 0 && ts <= run ? w - (run - ts) : w;
}
