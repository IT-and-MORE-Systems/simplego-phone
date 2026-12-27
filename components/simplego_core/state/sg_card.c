/**
 * SimpleGo - sg_card.c
 * The memory card while the core runs (sg_card.h)
 *
 * Without a card nothing is lost: received messages stay at the relay
 * (no ACK for what is not stored), written ones wait in the outbox (NVS).
 * When the card stops answering, everything the core keeps in RAM about its
 * files is dropped before a card is set up again. So another card is read
 * as at a start with it: nothing known of the first one is written to it,
 * and what is on it stays.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "sg_card.h"
#include "core_platform.h"
#include "smp_history.h"
#include "smp_storage.h"
#if CONFIG_SIMPLEGO_FILES
#include "sg_files.h"
#endif

#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "SG_CARD";

#define ASK_MS          3000    /* a card in use is asked whether it answers */
#define AGAIN_FIRST_MS  1000
#define AGAIN_MAX_MS    10000

static bool s_away;
static volatile sg_sd_state_t s_told;
static int64_t s_next_ms;               /* s_away: the next try; else: asked again */
static uint32_t s_pause_ms;

sg_sd_state_t card_state(void)
{
    return s_told;
}

card_news_t card_tick(bool chats)
{
    int64_t now = esp_timer_get_time() / 1000;
    if (!s_away) {
        if (smp_storage_sd_available()) {
            if (now < s_next_ms) return CARD_SAME;
            s_next_ms = now + ASK_MS;
            sg_platform_sd_check();
            if (smp_storage_sd_available()) return CARD_SAME;
        }
        ESP_LOGW(TAG, "no memory card: messages wait");
        s_away = true;
        s_pause_ms = 0;
        s_next_ms = now;                /* a card that only stumbled is back at once */
#if CONFIG_SIMPLEGO_FILES
        sg_files_close();
#endif
        smp_history_card_gone();
    }
    if (now < s_next_ms) return CARD_SAME;
    if (!smp_storage_sd_again()) {
        s_pause_ms = s_pause_ms ? s_pause_ms * 2 : AGAIN_FIRST_MS;
        if (s_pause_ms > AGAIN_MAX_MS) s_pause_ms = AGAIN_MAX_MS;
        s_next_ms = esp_timer_get_time() / 1000 + s_pause_ms;
        sg_sd_state_t st = sg_platform_sd_state();
        if (st == SG_SD_OK) st = SG_SD_NONE;    /* a device that does not tell */
        if (st == s_told) return CARD_SAME;
        s_told = st;
        return CARD_AWAY;
    }
    ESP_LOGI(TAG, "the memory card is there again");
    s_away = false;
    s_told = SG_SD_OK;
    s_next_ms = now + ASK_MS;
    if (chats) {
#if CONFIG_SIMPLEGO_FILES
        int rc = sg_files_open();
        if (rc != SG_FILES_OK) ESP_LOGW(TAG, "file index not opened (%d)", rc);
#endif
        smp_history_card_back();
    }
    return CARD_BACK;
}
