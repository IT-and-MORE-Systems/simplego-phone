/**
 * SimpleGo - sg_storage.h
 * The SD card, for components next to the core (the Tor component)
 *
 * As agreed in SimpleGo Engineering Communication #002 (B2): one SD mount
 * lifecycle, owned by the core (sd_mount() through sg_platform_t); this
 * header only wraps what exists.
 *
 *  - The card is mounted at sg_storage_root() ("/sdcard") once the core
 *    mounted it (simplego_core_mount_storage). While the device runs it may
 *    be pulled or stop answering; every file operation then fails, open
 *    files stay invalid, and the core sets it up again when it is back.
 *  - The messenger keeps its files under "/sdcard/simplego/"; the Tor
 *    component owns "/sdcard/simplego_tor/" alone.
 *  - sg_storage_lock() is the lock the core takes around its own SD file
 *    operations (sg_platform_t.storage_lock: where SD and display share a
 *    SPI bus, the display's recursive mutex; on the ESP32-P4
 *    board no lock, as the SDMMC driver serialises its two slots). It is
 *    recursive. Hold it per file operation, never across a network
 *    operation. On the P4 the SD card shares its controller with the C6
 *    link, so long writes also cost network latency: write in moderate
 *    chunks.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef SG_STORAGE_H
#define SG_STORAGE_H

#include <stdbool.h>
#include <stdint.h>
#include "sg_platform.h"

#ifdef __cplusplus
extern "C" {
#endif

/** True while the SD card is mounted and answers. */
bool        sg_storage_sd_mounted(void);

/** What the user is told about the card: SG_SD_OK, there is none, or it does
 *  not answer. A card that just stopped answering is asked once more first.
 *  SG_EVT_CARD (simplego_core.h) says when it changes. Any task. */
sg_sd_state_t sg_storage_card(void);

/** Mount point of the SD card: "/sdcard". */
const char *sg_storage_root(void);

/** Take the storage lock (recursive, the same lock the core uses). False
 *  if it was not free within timeout_ms. */
bool        sg_storage_lock(uint32_t timeout_ms);

/** Release the storage lock (after a successful sg_storage_lock). */
void        sg_storage_unlock(void);

#ifdef __cplusplus
}
#endif

#endif /* SG_STORAGE_H */
