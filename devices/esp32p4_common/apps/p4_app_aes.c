/**
 * SimpleGo - p4_app_aes.c
 * Apps 19: AES-256-GCM on the AES engine (p4_app_aes.h)
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "p4_app_aes.h"

#include <string.h>
#include "sdkconfig.h"
#include "aes/esp_aes_gcm.h"
#include "mbedtls/private/cipher.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "sodium.h"

static const char *TAG = "P4_AES";

int p4_app_aes256gcm(const uint8_t key[32], const uint8_t nonce[12], const uint8_t *aad, size_t aad_len, uint8_t *buf,
                     size_t n, uint8_t tag[16])
{
    /* not on the stack: a task of an App may have its stack in PSRAM */
    esp_gcm_context *c = heap_caps_malloc(sizeof(*c), MALLOC_CAP_INTERNAL);
    if (!c) return -1;
    esp_aes_gcm_init(c);
    int rc = esp_aes_gcm_setkey(c, MBEDTLS_CIPHER_ID_AES, key, 256);
    if (rc == 0) rc = esp_aes_gcm_crypt_and_tag(c, ESP_AES_ENCRYPT, n, nonce, 12, aad, aad_len, buf, buf, 16, tag);
    esp_aes_gcm_free(c);
    sodium_memzero(c, sizeof(*c));
    heap_caps_free(c);
    if (rc == 0) return 0;
    sodium_memzero(buf, n);
    return -1;
}

#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE

static bool is(const uint8_t *b, size_t n, const char *hex)
{
    char h[3];
    for (size_t i = 0; i < n; i++) {
        snprintf(h, sizeof(h), "%02x", b[i]);
        if (memcmp(h, hex + 2 * i, 2) != 0) return false;
    }
    return true;
}

/* a byte at a place: what goes in, and the key, are made from a number */
static void fill(uint8_t *b, size_t n, unsigned seed)
{
    for (size_t i = 0; i < n; i++) b[i] = (uint8_t)((i * 167 + seed * 89 + (i >> 8) * 31) ^ (seed >> 3));
}

bool p4_app_aes_check(void)
{
    static const uint8_t key15[32] = { 0xfe, 0xff, 0xe9, 0x92, 0x86, 0x65, 0x73, 0x1c, 0x6d, 0x6a, 0x8f, 0x94, 0x67, 0x30, 0x83, 0x08,
                                       0xfe, 0xff, 0xe9, 0x92, 0x86, 0x65, 0x73, 0x1c, 0x6d, 0x6a, 0x8f, 0x94, 0x67, 0x30, 0x83, 0x08 };
    static const uint8_t iv15[12] = { 0xca, 0xfe, 0xba, 0xbe, 0xfa, 0xce, 0xdb, 0xad, 0xde, 0xca, 0xf8, 0x88 };
    static const uint8_t pt15[64] = { 0xd9, 0x31, 0x32, 0x25, 0xf8, 0x84, 0x06, 0xe5, 0xa5, 0x59, 0x09, 0xc5, 0xaf, 0xf5, 0x26, 0x9a,
                                      0x86, 0xa7, 0xa9, 0x53, 0x15, 0x34, 0xf7, 0xda, 0x2e, 0x4c, 0x30, 0x3d, 0x8a, 0x31, 0x8a, 0x72,
                                      0x1c, 0x3c, 0x0c, 0x95, 0x95, 0x68, 0x09, 0x53, 0x2f, 0xcf, 0x0e, 0x24, 0x49, 0xa6, 0xb5, 0x25,
                                      0xb1, 0x6a, 0xed, 0xf5, 0xaa, 0x0d, 0xe6, 0x57, 0xba, 0x63, 0x7b, 0x39, 0x1a, 0xaf, 0xd2, 0x55 };
    static const uint8_t aad16[20] = { 0xfe, 0xed, 0xfa, 0xce, 0xde, 0xad, 0xbe, 0xef, 0xfe, 0xed, 0xfa, 0xce, 0xde, 0xad, 0xbe, 0xef, 0xab, 0xad, 0xda, 0xd2 };
    static const uint8_t zero[32] = { 0 };
    uint8_t b[64], t[16];
    int ok = 0;
    ok += p4_app_aes256gcm(zero, zero, NULL, 0, b, 0, t) == 0 && is(t, 16, "530f8afbc74536b9a963b4f1c4cb738b");
    memset(b, 0, 16);
    ok += p4_app_aes256gcm(zero, zero, NULL, 0, b, 16, t) == 0 && is(b, 16, "cea7403d4d606b6e074ec5d3baf39d18") &&
          is(t, 16, "d0d1c8a799996bf0265b98b5d48ab919");
    memcpy(b, pt15, 64);
    ok += p4_app_aes256gcm(key15, iv15, NULL, 0, b, 64, t) == 0 && is(t, 16, "b094dac5d93471bdec1a502270e3cc6c") &&
          is(b, 16, "522dc1f099567d07f47f37a32a84427d");
    memcpy(b, pt15, 64);
    ok += p4_app_aes256gcm(key15, iv15, aad16, 20, b, 60, t) == 0 && is(t, 16, "76fc6ece0f4e1768cddf8853bb2d551b");

    /* the same input at other places has to give the same */
    enum { N = 65552 };
    uint8_t *a = heap_caps_malloc(N + 64, MALLOC_CAP_SPIRAM), *c = heap_caps_malloc(N + 64, MALLOC_CAP_SPIRAM);
    uint8_t *in = heap_caps_malloc(4096 + 64, MALLOC_CAP_INTERNAL), t2[16], k[32], iv[12];
    static const size_t len[] = { 1, 15, 16, 17, 31, 63, 64, 65, 127, 128, 1000, 1600, 4095, 4096, 16384, 65535, 65536 };
    int same = 0, all = 0;
    for (size_t i = 0; a && c && in && i < sizeof(len) / sizeof(len[0]); i++) {
        for (int off = 0; off < 3; off++) {
            static const int at[] = { 0, 1, 20 };
            size_t n = len[i];
            fill(k, 32, (unsigned)i);
            fill(iv, 12, (unsigned)i + 7);
            fill(a, n, (unsigned)i);
            memcpy(c + at[off], a, n);
            all++;
            bool good = p4_app_aes256gcm(k, iv, k, 32, a, n, t) == 0 && p4_app_aes256gcm(k, iv, k, 32, c + at[off], n, t2) == 0 &&
                        memcmp(a, c + at[off], n) == 0 && memcmp(t, t2, 16) == 0;
            if (good && n <= 4096) {
                fill(in + at[off], n, (unsigned)i);
                good = p4_app_aes256gcm(k, iv, k, 32, in + at[off], n, t2) == 0 && memcmp(a, in + at[off], n) == 0 && memcmp(t, t2, 16) == 0;
            }
            same += good;
        }
    }
    int64_t t0 = esp_timer_get_time();
    for (int i = 0; a && i < 16; i++) p4_app_aes256gcm(k, iv, k, 32, a, 65536, t);
    int64_t us = esp_timer_get_time() - t0;
    heap_caps_free(a);
    heap_caps_free(c);
    heap_caps_free(in);
    bool pass = ok == 4 && all && same == all;
    ESP_LOGI(TAG, "TEST: AES-256-GCM %s: %d of 4 known answers, %d of %d lengths and places the same; 1 MiB in %lld ms",
             pass ? "PASS" : "FAIL", ok, same, all, (long long)(us / 1000));
    return pass;
}
#endif
