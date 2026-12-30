/**
 * SimpleGo - p4_platform.c
 * The platform interface of the core (sg_platform.h) on the ESP32-P4
 * boards: the memory card (p4_sd.c) and the network state of the Wi-Fi link
 * through the ESP32-C6 (p4_wifi.c). The card and the C6 share the SDMMC
 * controller; the driver serialises the two slots, so the core needs no bus
 * lock (storage_lock stays at its default).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "p4_platform.h"
#include "p4_sd.h"
#include "p4_wifi.h"
#include "p4_tor.h"
#include "simplego_core.h"
#include "sg_platform.h"

#include "esp_log.h"

static const char *TAG_TR = "P4_TRANSPORT";

/* Step 4 of a mode change, and once after the core read the stored mode.
 * SNTP is the only direct traffic of the device's own that the mode
 * decides; Phone 19t: TOR_STRICT starts the Tor component (if the image
 * has it), DIRECT stops it. */
static void p4_transport_mode_changed(sg_transport_mode_t mode)
{
    const bool strict = mode == SG_TRANSPORT_TOR_STRICT;
    ESP_LOGI(TAG_TR, "transport mode %s: SNTP %s", strict ? "TOR_STRICT" : "DIRECT",
             strict ? "off" : "allowed");
    p4_wifi_sntp_allow(!strict);
    p4_tor_mode(strict);
}

#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
/* Phone 19i, test builds: during the simulated Tor start the core sees no
 * network, as it opens no relay connection before a real Tor is ready
 * (TOR_STRICT); so the simulator shows what the start really holds */
static bool p4_net_up(void)
{
    return p4_wifi_is_up() && !p4_torsim_holds_relay();
}
#define P4_NET_UP p4_net_up
#else
#define P4_NET_UP p4_wifi_is_up
#endif

static const sg_platform_t s_p4_platform = {
    .sd_mount   = p4_sd_mount,
    .sd_unmount = p4_sd_unmount,
    .sd_state   = p4_sd_state,
    .sd_check   = p4_sd_check,
    .network_up = P4_NET_UP,
    .transport_mode_changed = p4_transport_mode_changed,
    .handshake_priority = p4_tor_handshake_priority,
};

void p4_platform_register(void)
{
    simplego_core_set_platform(&s_p4_platform);
}
