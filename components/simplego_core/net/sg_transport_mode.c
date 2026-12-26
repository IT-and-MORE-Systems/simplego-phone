/**
 * SimpleGo - sg_transport_mode.c
 * The stored transport mode (sg_transport_mode.h).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "sg_transport_mode.h"
#include "sg_profile.h"
#include "smp_storage.h"

#include "esp_log.h"
#include "nvs.h"

static const char *TAG = "SG_TRMODE";

#define MODE_KEY "tr_mode"

typedef enum { MODE_STORED, MODE_NEVER, MODE_UNKNOWN } found_t;

static found_t look(sg_transport_mode_t *m)
{
    uint8_t v = 0;
    size_t n = 0;
    esp_err_t e = smp_storage_load_pair(MODE_KEY, &v, 1, &n);
    if (e == ESP_OK && n == 1 && (v == SG_TRANSPORT_DIRECT || v == SG_TRANSPORT_TOR_STRICT)) {
        *m = (sg_transport_mode_t)v;
        return MODE_STORED;
    }
    /* "not found" alone proves nothing: NVS drops a damaged entry. A device
     * this firmware has been on has one. */
    if (e == ESP_ERR_NVS_NOT_FOUND && !sg_profile_has_copies()) {
        *m = SG_TRANSPORT_DIRECT;
        return MODE_NEVER;
    }
    ESP_LOGE(TAG, "the transport mode cannot be read: no direct connection");
    *m = SG_TRANSPORT_TOR_STRICT;
    return MODE_UNKNOWN;
}

bool sg_transport_mode_load(sg_transport_mode_t *m)
{
    return look(m) != MODE_UNKNOWN;
}

bool sg_transport_mode_save(sg_transport_mode_t m)
{
    uint8_t v = (uint8_t)m;
    smp_storage_replace(MODE_KEY);
    smp_storage_replace(MODE_KEY "2");
    return smp_storage_save_pair(MODE_KEY, &v, 1) == ESP_OK;
}

bool sg_transport_mode_settle(void)
{
    if (sg_profile_has_copies()) return true;
    sg_transport_mode_t m;
    found_t f = look(&m);
    return f == MODE_STORED || (f == MODE_NEVER && sg_transport_mode_save(SG_TRANSPORT_DIRECT));
}
