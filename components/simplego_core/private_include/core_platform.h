/**
 * SimpleGo - core_platform.h
 * The core's calls into the device: the functions registered with
 * simplego_core_set_platform() (sg_platform.h), or their defaults.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef CORE_PLATFORM_H
#define CORE_PLATFORM_H

#include "sg_platform.h"

int  sg_platform_sd_mount(void);
void sg_platform_sd_unmount(void);
sg_sd_state_t sg_platform_sd_state(void);
void sg_platform_sd_check(void);
bool sg_platform_storage_lock(uint32_t timeout_ms);
void sg_platform_storage_unlock(void);
bool sg_platform_network_up(void);
void sg_platform_transport_mode_changed(sg_transport_mode_t mode);
int  sg_platform_handshake_priority(void);

#endif /* CORE_PLATFORM_H */
