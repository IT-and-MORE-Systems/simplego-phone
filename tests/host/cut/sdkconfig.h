/* The settings the power cut test builds with: FatFs as in the Phone's
 * sdkconfig (ESP-IDF 6.1.1, long names, one buffer per file); only the
 * long name buffer is on the stack here, because on a 64-bit host the two
 * declarations of ff_memalloc differ */
#pragma once
#define CONFIG_FATFS_VOLUME_COUNT 2
#define CONFIG_FATFS_LFN_STACK 1
#define CONFIG_FATFS_MAX_LFN 255
#define CONFIG_FATFS_CODEPAGE 437
#define CONFIG_FATFS_FS_LOCK 0
#define CONFIG_FATFS_TIMEOUT_MS 10000
#define CONFIG_FATFS_PER_FILE_CACHE 1
#define CONFIG_FATFS_USE_DYN_BUFFERS 0
#define CONFIG_FATFS_USE_FASTSEEK 0
#define CONFIG_FATFS_USE_LABEL 0
#define CONFIG_FATFS_USE_STRFUNC_NONE 1
#define CONFIG_WL_SECTOR_SIZE 4096
#define CONFIG_SIMPLEGO_FILES 1
#define portTICK_PERIOD_MS 1
#ifndef MAX
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#endif
#ifndef MIN
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#endif
