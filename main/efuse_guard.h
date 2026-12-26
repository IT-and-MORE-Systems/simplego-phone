/**
 * SimpleGo - efuse_guard.h
 * Phone 38: an image that burns eFuses runs on the one board it was built for
 * (efuse_guard.cmake). The first line of app_main, before anything touches
 * the NVS: with an encrypted NVS its first start is what burns the key.
 *
 * Secure Boot and flash encryption are set up by the bootloader, before any
 * line of this runs: for them only the stop at the build protects the board.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef EFUSE_GUARD_H
#define EFUSE_GUARD_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <strings.h>

/* allowed: "aa:bb:cc:dd:ee:ff" */
static inline bool efuse_guard_is(const uint8_t mac[6], const char *allowed)
{
    char own[18];
    snprintf(own, sizeof(own), "%02x:%02x:%02x:%02x:%02x:%02x", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    return allowed && strcasecmp(own, allowed) == 0;
}

#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#if CONFIG_NVS_SEC_KEY_PROTECT_USING_HMAC || CONFIG_SECURE_BOOT || CONFIG_SECURE_FLASH_ENC_ENABLED || CONFIG_BOOTLOADER_APP_ANTI_ROLLBACK
#ifndef SIMPLEGO_BURN_EFUSES_ON
#error "this configuration burns eFuses: see main/efuse_guard.cmake"
#endif
#include "esp_log.h"
#include "esp_mac.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
/** Returns on the board the image is for; on any other one it says so and
 *  stops here. */
static inline void efuse_guard(void)
{
    uint8_t mac[6] = { 0 };
    if (esp_efuse_mac_get_default(mac) == ESP_OK && efuse_guard_is(mac, SIMPLEGO_BURN_EFUSES_ON)) return;
    ESP_LOGE("EFUSE_GUARD", "this image burns eFuses and is for the board " SIMPLEGO_BURN_EFUSES_ON
             ", not for this one: stopped, nothing was burned");
    for (;;) vTaskDelay(pdMS_TO_TICKS(1000));
}
#else
static inline void efuse_guard(void) {}     /* nothing in this image burns one */
#endif
#endif

#endif /* EFUSE_GUARD_H */
