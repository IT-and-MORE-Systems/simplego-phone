#pragma once
/* the NVS of the power cut test (cut_env.c): one write per entry, and what
 * NVS 6.1.1 does with an entry whose checksum is wrong */
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
typedef uint32_t nvs_handle_t;
typedef struct cut_nvs_it *nvs_iterator_t;
typedef enum { NVS_READONLY, NVS_READWRITE } nvs_open_mode_t;
typedef enum { NVS_TYPE_STR = 0x21, NVS_TYPE_BLOB = 0x42, NVS_TYPE_ANY = 0xff } nvs_type_t;
typedef struct { char namespace_name[16]; char key[16]; nvs_type_t type; } nvs_entry_info_t;
typedef struct { size_t used_entries, free_entries, total_entries, namespace_count; } nvs_stats_t;
#define NVS_DEFAULT_PART_NAME "nvs"
esp_err_t nvs_open(const char *ns, nvs_open_mode_t m, nvs_handle_t *h);
void nvs_close(nvs_handle_t h);
esp_err_t nvs_commit(nvs_handle_t h);
esp_err_t nvs_set_blob(nvs_handle_t h, const char *k, const void *v, size_t n);
esp_err_t nvs_get_blob(nvs_handle_t h, const char *k, void *v, size_t *n);
esp_err_t nvs_erase_key(nvs_handle_t h, const char *k);
esp_err_t nvs_entry_find(const char *part, const char *ns, nvs_type_t t, nvs_iterator_t *it);
esp_err_t nvs_entry_next(nvs_iterator_t *it);
esp_err_t nvs_entry_info(nvs_iterator_t it, nvs_entry_info_t *out);
void nvs_release_iterator(nvs_iterator_t it);
esp_err_t nvs_get_stats(const char *part, nvs_stats_t *st);
