/**
 * SimpleGo - test_nvs_cut.c
 * Phone 38: the power goes while ESP-IDF's own NVS (6.1.1, its sources as
 * they are) replaces a record: at every write and erase of the flash, before
 * it, half of it, and after it. test_power_cut takes the NVS for a store that
 * has the old or the new value afterwards; here is whether that is true.
 *
 * test_nvs_cut [-v]
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_partition.h"
#include "nvs.h"
#include "nvs_flash.h"

uint32_t esp_rom_crc32_le(uint32_t crc, const uint8_t *b, uint32_t n)
{
    crc = ~crc;
    while (n--) {
        crc ^= *b++;
        for (int k = 0; k < 8; k++) crc = crc >> 1 ^ (crc & 1 ? 0xedb88320u : 0);
    }
    return ~crc;
}

#define PAGES 6
#define SIZE  (PAGES * 4096)
static uint8_t s_flash[SIZE];
static const esp_partition_t P = { .type = 1, .subtype = 2, .size = SIZE, .erase_size = 4096, .label = "nvs" };
static long s_op, s_cut = -1;
static int s_how;                       /* 0: nothing of it, 1: half, 2: all */
static bool s_off;

const esp_partition_t *esp_partition_find_first(esp_partition_type_t t, esp_partition_subtype_t s, const char *l)
{
    (void)t; (void)s;
    return l && !strcmp(l, "nvs") ? &P : NULL;
}
esp_err_t esp_partition_read(const esp_partition_t *p, size_t o, void *d, size_t n)
{
    if (o + n > p->size) return ESP_ERR_INVALID_SIZE;
    memcpy(d, s_flash + o, n);
    return ESP_OK;
}
esp_err_t esp_partition_read_raw(const esp_partition_t *p, size_t o, void *d, size_t n) { return esp_partition_read(p, o, d, n); }

/* how much of this operation reaches the flash */
static size_t goes(size_t n)
{
    if (s_off) return 0;
    if (s_op++ != s_cut) return n;
    s_off = true;
    return s_how == 0 ? 0 : s_how == 1 ? n / 2 : n;
}
esp_err_t esp_partition_write(const esp_partition_t *p, size_t o, const void *s, size_t n)
{
    if (o + n > p->size) return ESP_ERR_INVALID_SIZE;
    n = goes(n);
    for (size_t i = 0; i < n; i++) s_flash[o + i] &= ((const uint8_t *)s)[i];
    return ESP_OK;
}
esp_err_t esp_partition_write_raw(const esp_partition_t *p, size_t o, const void *s, size_t n) { return esp_partition_write(p, o, s, n); }
esp_err_t esp_partition_erase_range(const esp_partition_t *p, size_t o, size_t n)
{
    if (o + n > p->size) return ESP_ERR_INVALID_SIZE;
    memset(s_flash + o, 0xff, goes(n));
    return ESP_OK;
}

/* records of the sizes the device has: a ratchet, a journal, a handshake, small ones */
static const struct { const char *key; size_t len; } REC[] = {
    { "rat_00", 560 }, { "rj_00", 5700 }, { "hand_00", 90 }, { "hr_00", 700 }, { "obx_00", 120 }, { "still", 300 }, { "counter", 40 },
};
#define N ((int)(sizeof(REC) / sizeof(REC[0])))
static int s_ver[N];
static uint8_t s_b[6000], s_r[6000];

static void value(int k, int v, uint8_t *b) { for (size_t i = 0; i < REC[k].len; i++) b[i] = (uint8_t)(v * 7 + k + i * 13 + (i >> 8)); }

static nvs_handle_t s_h;
static bool up(void)
{
    nvs_flash_deinit();
    return nvs_flash_init() == ESP_OK && nvs_open("rec", NVS_READWRITE, &s_h) == ESP_OK;
}
static void down(void) { nvs_close(s_h); }

/* -1: not there, -2: something else */
static int which(int k, int v)
{
    size_t n = sizeof(s_r);
    if (nvs_get_blob(s_h, REC[k].key, s_r, &n) != ESP_OK) return -1;
    if (n != REC[k].len) return -2;
    for (int i = 0; i < 2; i++) {
        value(k, v - i, s_b);
        if (v - i >= 0 && memcmp(s_b, s_r, n) == 0) return v - i;
    }
    return -2;
}

int main(int argc, char **argv)
{
    bool verbose = argc > 1 && !strcmp(argv[1], "-v");
    static uint8_t keep[SIZE];
    static const char *const HOW[] = { "before", "half of", "after" };
    long runs = 0, gone = 0, other = 0, noinit = 0, later = 0;
    memset(s_flash, 0xff, SIZE);
    if (!up()) { printf("FAIL the NVS does not start\n"); return 1; }
    for (int k = 0; k < N; k++) { value(k, 0, s_b); nvs_set_blob(s_h, REC[k].key, s_b, REC[k].len); nvs_commit(s_h); }
    down();
    unsigned rnd = 1;
    for (int save = 0; save < 260; save++) {
        rnd = rnd * 1103515245u + 12345u;
        int k = (int)((rnd >> 16) % (N - 2));           /* "still" is never written again */
        if (k == 1 && save % 3) k = 0;
        memcpy(keep, s_flash, SIZE);
        long ops = 0;
        for (long c = -1; c < ops; c++) for (int how = 0; how < (c < 0 ? 1 : 3); how++) {
            memcpy(s_flash, keep, SIZE);
            s_cut = -1; s_off = false;
            if (!up()) { noinit++; continue; }
            s_op = 0; s_cut = c; s_how = how;
            value(k, s_ver[k] + 1, s_b);
            nvs_set_blob(s_h, REC[k].key, s_b, REC[k].len);
            nvs_commit(s_h);
            if (c < 0) ops = s_op;
            down();
            s_cut = -1; s_off = false;
            if (c < 0) continue;
            runs++;
            if (!up()) { noinit++; if (verbose) printf("save %d, %s op %ld of %ld: no start\n", save, HOW[how], c, ops); continue; }
            for (int i = 0; i < N; i++) {
                int w = which(i, i == k ? s_ver[i] + 1 : s_ver[i]);
                if (w == -1) gone++;
                if (w == -2) other++;
                if (w < 0 && verbose) printf("save %d of %s, %s op %ld of %ld: %s is %s\n", save, REC[k].key, HOW[how], c, ops, REC[i].key, w == -1 ? "gone" : "something else");
            }
            /* and the next save works */
            value(k, s_ver[k] + 2, s_b);
            if (nvs_set_blob(s_h, REC[k].key, s_b, REC[k].len) != ESP_OK || which(k, s_ver[k] + 2) != s_ver[k] + 2) later++;
            down();
        }
        memcpy(s_flash, keep, SIZE);
        if (!up()) break;
        s_ver[k]++;
        value(k, s_ver[k], s_b);
        nvs_set_blob(s_h, REC[k].key, s_b, REC[k].len);
        nvs_commit(s_h);
        down();
    }
    int bad = 0;
#define CHECK(c, ...) do { bool c_ = (c); bad += !c_; printf("%s ", c_ ? "ok  " : "FAIL"); printf(__VA_ARGS__); printf("\n"); } while (0)
    CHECK(runs > 3000, "%ld cuts while a record is replaced", runs);
    CHECK(noinit == 0, "the NVS starts after every one (%ld do not)", noinit);
    CHECK(gone == 0, "no record is gone (%ld)", gone);
    CHECK(other == 0, "every record is the old or the new one (%ld are not)", other);
    CHECK(later == 0, "the next save works (%ld do not)", later);
    printf("%s\n", bad ? "FAIL" : "PASS");
    return bad != 0;
}
