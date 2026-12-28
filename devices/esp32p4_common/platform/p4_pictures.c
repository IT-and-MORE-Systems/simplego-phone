/**
 * SimpleGo - p4_pictures.c
 * Phone 38c: the "pictures" partition (p4_pictures.h)
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "p4_pictures.h"
#include "p4_pictures_gen.h"

#include <stdbool.h>
#include <string.h>
#include "esp_log.h"
#include "esp_partition.h"
#include "esp_timer.h"
#include "sodium.h"

#if P4_PICTURES_BYTES
static const char *TAG = "PICTURES";

#define PART_SUBTYPE    ((esp_partition_subtype_t)0x44)

static const uint8_t *map_and_check(void)
{
    static const uint8_t want[32] = P4_PICTURES_SHA256;
    const esp_partition_t *p = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, PART_SUBTYPE, "pictures");
    if (!p || p->size < P4_PICTURES_BYTES) {
        ESP_LOGW(TAG, "no \"pictures\" partition of %u bytes: the App pages show no pictures",
                 P4_PICTURES_BYTES);
        return NULL;
    }
    const void *m = NULL;
    esp_partition_mmap_handle_t h;
    int64_t t0 = esp_timer_get_time();
    esp_err_t e = esp_partition_mmap(p, 0, P4_PICTURES_BYTES, ESP_PARTITION_MMAP_DATA, &m, &h);
    if (e != ESP_OK) {
        ESP_LOGW(TAG, "partition not mapped (%s): the App pages show no pictures", esp_err_to_name(e));
        return NULL;
    }
    uint8_t got[32];
    crypto_hash_sha256(got, m, P4_PICTURES_BYTES);
    if (memcmp(got, want, sizeof(got)) != 0) {
        ESP_LOGW(TAG, "the partition holds another file than this build's (\"idf.py flash\" writes it): "
                      "the App pages show no pictures");
        esp_partition_munmap(h);
        return NULL;
    }
    ESP_LOGI(TAG, "%u bytes of pictures checked in %lld ms", P4_PICTURES_BYTES,
             (esp_timer_get_time() - t0) / 1000);
    return m;
}
#endif

const uint8_t *p4_pictures_file(void)
{
#if P4_PICTURES_BYTES
    static const uint8_t *s_file;
    static bool s_done;
    if (!s_done) {
        s_file = map_and_check();
        s_done = true;
    }
    return s_file;
#else
    return NULL;
#endif
}
