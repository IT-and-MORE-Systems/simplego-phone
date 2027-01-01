/**
 * SimpleGo - p4_app_aes.h
 * Apps 19: AES-256-GCM on the ESP32-P4's AES engine, for an App that encrypts
 * files.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef P4_APP_AES_H
#define P4_APP_AES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** buf encrypted in place, the tag apart from it. 0 or -1 (buf is then
 *  zeroed). Any task but the UI's: the engine is shared. */
int p4_app_aes256gcm(const uint8_t key[32], const uint8_t nonce[12], const uint8_t *aad, size_t aad_len, uint8_t *buf,
                     size_t n, uint8_t tag[16]);

/** Known answers (the GCM specification's test cases 13 to 16), lengths and
 *  places in memory the engine treats differently, against the core's own
 *  AES. Test builds: the console's "aes". Logs one line. */
bool p4_app_aes_check(void);

#endif /* P4_APP_AES_H */
