#pragma once
#include <stdint.h>
#include <string.h>
static inline int esp_efuse_mac_get_default(uint8_t *m) { memset(m, 0x42, 6); return 0; }
