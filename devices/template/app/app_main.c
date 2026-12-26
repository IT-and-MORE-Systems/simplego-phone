/**
 * SimpleGo - app_main.c (template)
 * The start order of a device. The Phone's version: devices/esp32p4_common/app/.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#include "esp_log.h"
#include "nvs_flash.h"

#include "efuse_guard.h"
#include "simplego_core.h"      /* the core's API: the only core header */
#include "template_platform.h"

static const char *TAG = "APP";

/* Core events arrive on the core's tasks: copy them to the UI's own queue
 * and handle them on the UI task (see main/main.c, core_event_handler). */
static void on_core_event(const sg_event_t *evt, void *ctx)
{
    (void)ctx;
    ESP_LOGI(TAG, "core event %d", (int)evt->type);
}

void app_main(void)
{
    efuse_guard();                        /* first: an image that burns eFuses runs on its board only */
    ESP_LOGI(TAG, "SimpleGo %s", simplego_core_version());

    template_platform_register();          /* before simplego_core_init */
    if (simplego_core_init() != 0) return;

    esp_err_t ret = nvs_flash_init();     /* plain or encrypted NVS */
    /* never erased here, whatever ESP-IDF's examples do: contacts, keys and
     * the device secret are in it, and an NVS that does not start now may
     * start again (a newer format, seen by an older image) */
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "NVS: %s", esp_err_to_name(ret));
        return;     /* show a page that says so, see ui_storage_unreadable_show of the P4 */
    }

    if (simplego_core_load() != 0) return;

    /* display and UI here */
    simplego_core_set_event_handler(on_core_event, NULL);

    simplego_core_mount_storage();         /* SD card, if the board has one */

    /* bring the network up here; the platform's network_up reports it */

    simplego_core_run();                   /* blocks */
}
