/**
 * SimpleGo - sg_onion.c
 * Apps 19: the name of a version 3 onion service and its key (rend-spec-v3,
 * section 6): base32(key | check | 3), check the first two bytes of
 * SHA3-256(".onion checksum" | key | 3).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "sg_app_http.h"

#include <string.h>
#include "sodium.h"

#define RAW 35      /* 56 characters */

static void raw_of(const uint8_t key[32], uint8_t raw[RAW])
{
    static const char what[] = ".onion checksum";
    uint8_t in[sizeof(what) - 1 + 33], h[32];
    memcpy(in, what, sizeof(what) - 1);
    memcpy(in + sizeof(what) - 1, key, 32);
    in[sizeof(in) - 1] = 3;
    crypto_hash_sha3256(h, in, sizeof(in));
    memcpy(raw, key, 32);
    raw[32] = h[0];
    raw[33] = h[1];
    raw[34] = 3;
}

void sg_onion_name(const uint8_t key[32], char out[SG_ONION_NAME_MAX])
{
    static const char abc[] = "abcdefghijklmnopqrstuvwxyz234567";
    uint8_t raw[RAW];
    raw_of(key, raw);
    for (int i = 0; i < 56; i++) {
        int bit = i * 5, v = raw[bit / 8] << 8 | (bit / 8 + 1 < RAW ? raw[bit / 8 + 1] : 0);
        out[i] = abc[v >> (11 - bit % 8) & 31];
    }
    memcpy(out + 56, ".onion", 7);
}

bool sg_onion_key(const char *name, uint8_t key[32])
{
    uint8_t raw[RAW] = { 0 }, want[RAW];
    if (!name || strlen(name) != 62 || strcmp(name + 56, ".onion") != 0) return false;
    for (int i = 0; i < 56; i++) {
        char c = name[i];
        int v = c >= 'a' && c <= 'z' ? c - 'a' : c >= '2' && c <= '7' ? c - '2' + 26 : -1;
        if (v < 0) return false;
        int bit = i * 5, at = v << (11 - bit % 8);
        raw[bit / 8] |= (uint8_t)(at >> 8);
        if (bit / 8 + 1 < RAW) raw[bit / 8 + 1] |= (uint8_t)at;
    }
    raw_of(raw, want);
    if (memcmp(raw, want, RAW) != 0) return false;
    memcpy(key, raw, 32);
    return true;
}
