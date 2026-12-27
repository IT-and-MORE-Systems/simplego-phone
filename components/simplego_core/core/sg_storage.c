/**
 * SimpleGo - sg_storage.c
 * The SD card for components next to the core (sg_storage.h)
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "sg_storage.h"
#include "sg_platform.h"
#include "core_platform.h"
#include "smp_storage.h"
#include "sg_card.h"

bool sg_storage_sd_mounted(void)
{
    return smp_storage_sd_available();
}

sg_sd_state_t sg_storage_card(void)
{
    return card_state();
}

const char *sg_storage_root(void)
{
    return SG_PLATFORM_SD_MOUNT_POINT;
}

bool sg_storage_lock(uint32_t timeout_ms)
{
    return sg_platform_storage_lock(timeout_ms);
}

void sg_storage_unlock(void)
{
    sg_platform_storage_unlock();
}
