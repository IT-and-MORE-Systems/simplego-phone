#pragma once
/* ESP-IDF's own NVS on a PC (test_nvs_foreign.c): what its sources expect
 * from other components, reduced to what a plain NVS uses */
#include <string.h>
#if defined(_WIN32) && !defined(__cplusplus) && !defined(mkdir)
#include <direct.h>
#include <sys/stat.h>
#define mkdir(p, m) _mkdir(p)           /* the C library here has no mode */
#endif
#define IDF_DEPRECATED(x)
typedef void *esp_blockdev_handle_t;
#ifdef __cplusplus
extern "C" {
#endif
static inline size_t strlcpy(char *d, const char *s, size_t n)
{
    size_t l = strlen(s);
    if (n) { size_t k = l < n - 1 ? l : n - 1; memcpy(d, s, k); d[k] = '\0'; }
    return l;
}
#ifdef __cplusplus
}
#endif
