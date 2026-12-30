/**
 * SimpleGo - sg_platform.h
 * What the protocol core needs from the device, and what the device tells
 * the core.
 *
 * Each device fills an sg_platform_t in its own code
 * (devices/<board>/platform/) and hands it to simplego_core_set_platform()
 * before simplego_core_init(), see docs/ADDING_NEW_DEVICE.md. The core is
 * its own component and does not link against device code: it only calls
 * what was registered. A NULL member keeps the default noted below.
 *
 * Contract beyond these functions:
 *  - NVS: the device initialises the default NVS partition (nvs_flash_init,
 *    plain or encrypted) before smp_storage_init(). The core keeps its
 *    state in the namespace "simplego".
 *  - SD card: if the device has one, sd_mount() mounts its FAT
 *    file system at SG_PLATFORM_SD_MOUNT_POINT. The chat history lives
 *    below it ("/sdcard/simplego/msgs"); without a card there is no
 *    history.
 *  - Clock: the core takes timestamps from time(). The device sets the
 *    clock (SNTP or a real-time clock); until then times are uptime.
 *  - Network: the core opens every relay connection through a transport
 *    (sg_transport.h): the built-in direct one (TCP through lwIP) or, in
 *    TOR_STRICT, the Tor transport the device registered. The device
 *    brings the network up (Wi-Fi, Wi-Fi on a companion chip, Ethernet,
 *    cellular) and reports it with network_up().
 *  - Tasks: the network task's core and stack memory are set in Kconfig
 *    (SIMPLEGO_CORE_NET_TASK_*); the app logic runs on the task that calls
 *    simplego_core_run(), which needs an internal RAM stack (NVS writes).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef SG_PLATFORM_H
#define SG_PLATFORM_H

#include <stdbool.h>
#include <stdint.h>
#include "sg_transport.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Where the device mounts the SD card */
#define SG_PLATFORM_SD_MOUNT_POINT "/sdcard"

/*============================================================================
 * Implemented by the device
 *==========================================================================*/

/** The SD card as the device sees it now (sd_state) */
typedef enum {
    SG_SD_OK = 0,       /* mounted, and nothing says otherwise */
    SG_SD_NONE,         /* no card, or it was pulled */
    SG_SD_FAILED,       /* a card that does not answer as it should, or cannot be read */
} sg_sd_state_t;

typedef struct {
    /** Mount the SD card at SG_PLATFORM_SD_MOUNT_POINT. Returns 0 if
     *  mounted, -1 if there is no card or no slot. Called by the core at the
     *  start (smp_storage_init_sd), with the storage bus lock held, and, if
     *  the device has sd_state, again in growing pauses while there is no
     *  card or it does not answer: it is then mounted anew, perhaps another
     *  one. Default: -1 (no card, no history). */
    int (*sd_mount)(void);

    /** Unmount the SD card (after a successful sd_mount). */
    void (*sd_unmount)(void);

    /** The card's state, only looked up: called often, from any task. Once
     *  it is not SG_SD_OK, every file operation below the mount point must
     *  fail, also on open files, until sd_mount() was called again and
     *  returned 0. Default: as sd_mount() said, for ever. */
    sg_sd_state_t (*sd_state)(void);

    /** Ask the card whether it still answers (sd_state tells); called every
     *  few seconds while the card is in use. Default: not asked. */
    void (*sd_check)(void);

    /** Take the lock of the bus the SD card shares with other devices (the
     *  display). Recursive: the same task may take it again.
     *  Returns false on timeout. Default: no lock (always true). */
    bool (*storage_lock)(uint32_t timeout_ms);

    /** Release storage_lock. */
    void (*storage_unlock)(void);

    /** True while the network is up (an IP address). Read from the core's
     *  tasks before connecting to a relay. Default: always up. */
    bool (*network_up)(void);

    /** The transport mode changed (sg_transport.h, API version 1): called
     *  at step 4 of a mode change and once after simplego_core_init(), from
     *  simplego_core_load(), with the stored mode. Runs on the task that
     *  changed the mode; must not block for long. The device starts or
     *  stops its Tor component and its own direct network paths (SNTP).
     *  NULL: the device has no Tor. */
    void (*transport_mode_changed)(sg_transport_mode_t mode);

    /** The FreeRTOS priority the task that connects to a relay needs at
     *  least during the TLS and SMP handshake, so that a transport that
     *  computes on the device (Tor) does not take the processor away from
     *  it: the relay ends a connection whose handshake takes over 60 s. The
     *  core raises the calling task to it once the stream is open and sets
     *  it back when the handshake has ended, however it ended; a task that is
     *  higher already stays as it is. Asked for every connection, from the
     *  connecting task, and at simplego_core_request_stop(): from there until
     *  the keys are wiped the task of simplego_core_run() has it, too, so
     *  that a lock does not wait for the transport's computing. NULL or 0:
     *  no change. */
    int (*handshake_priority)(void);
} sg_platform_t;

/** Register the device's platform functions. The table is used, not
 *  copied: keep it static. Call before simplego_core_init(). */
void simplego_core_set_platform(const sg_platform_t *platform);

/*============================================================================
 * Called by the device (implemented by the core)
 *==========================================================================*/

/** The radio of this chip is about to start (before esp_wifi_start).
 *  Until then the core's entropy source uses the SAR ADC; see
 *  smp_entropy.h. A device whose radio is on another chip (ESP32-P4)
 *  does not call these. */
void smp_entropy_rf_starting(void);

/** The radio start finished; ok is false if it failed. */
void smp_entropy_rf_started(bool ok);

#ifdef __cplusplus
}
#endif

#endif /* SG_PLATFORM_H */
