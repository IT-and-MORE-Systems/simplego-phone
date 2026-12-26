/**
 * SimpleGo - test_efuse_guard.c
 * Phone 38: an image that burns eFuses knows its own board (main/efuse_guard.h).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "../../main/efuse_guard.h"

int main(void)
{
    static const uint8_t mac[6] = { 0x30, 0xed, 0xa0, 0x02, 0x34, 0x5f };
    bool ok = efuse_guard_is(mac, "30:ed:a0:02:34:5f") && efuse_guard_is(mac, "30:ED:A0:02:34:5F");
    static const char *const no[] = { NULL, "", "30:ed:a0:02:34:5e", "30:ed:a0:02:34", "30:ed:a0:02:34:5f0", "30eda002345f", "00:00:00:00:00:00" };
    for (unsigned i = 0; i < sizeof(no) / sizeof(no[0]); i++) ok = ok && !efuse_guard_is(mac, no[i]);
    printf("%s   the board an image that burns eFuses is for, and no other one\n%s\n", ok ? "ok" : "FAIL", ok ? "PASS" : "FAIL");
    return !ok;
}
