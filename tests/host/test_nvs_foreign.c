/**
 * SimpleGo - test_nvs_foreign.c
 * Phone 38: the first start of a board that had another firmware. From the raw
 * bytes of the flash up: ESP-IDF's own NVS (6.1.1, its sources as they are),
 * the device's smp_storage.c, sg_transport_mode.c and sg_profile.c (included,
 * so that a restart can clear its state), in the order of the P4's app_main.
 *
 * What nvs_flash_init makes of other bytes in its partition, whether the
 * device then counts as new, and that nothing is written or erased where it
 * does not. The key partition holds other bytes in every case but the last
 * ones. test_profile.c has the rule itself, with every single trace.
 *
 * test_nvs_foreign [-v]    -v: what the NVS did, per case
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include <dirent.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <direct.h>
#define mkdir(p, m) _mkdir(p)           /* the C library here has no mode */
#endif
#include "../../components/simplego_core/state/sg_profile.c"
#include "nvs_flash.h"

static int s_ok, s_failed;
static bool s_verbose;
#define CHECK(c, ...) do { if (c) { s_ok++; printf("ok   "); } else { s_failed++; printf("FAIL "); } printf(__VA_ARGS__); printf("\n"); } while (0)

/* ---- the platform ---- */

static int64_t s_now;
int64_t esp_timer_get_time(void) { return s_now; }
int sg_entropy_fill(void *b, size_t n) { randombytes_buf(b, n); return SG_ENTROPY_OK; }
sg_arena_user_t sg_mem_arena_holder(void) { return (sg_arena_user_t)0; }
const char *sg_mem_arena_user_name(sg_arena_user_t u) { (void)u; return "-"; }
bool sg_mem_arena_reclaim(sg_arena_user_t w, uint32_t ms) { (void)w; (void)ms; return true; }
size_t heap_caps_get_largest_free_block(uint32_t c) { (void)c; return 0; }
int sg_sha256(const uint8_t *in, size_t n, uint8_t out[32]) { return crypto_hash_sha256(out, in, n); }
int sg_hkdf_sha256(const uint8_t *salt, size_t sl, const uint8_t *ikm, size_t il, const uint8_t *info, size_t nl, uint8_t *out, size_t ol)
{
    (void)salt; (void)sl;
    uint8_t prk[32], z[32] = { 0 }, t[128];
    crypto_auth_hmacsha256(prk, ikm, il, z);
    memcpy(t, info, nl);
    t[nl] = 1;
    crypto_auth_hmacsha256(out, t, nl + 1, prk);
    return ol == 32 ? 0 : -1;
}
void sg_memzero(void *p, size_t n) { sodium_memzero(p, n); }
int sg_platform_sd_mount(void) { return -1; }
void sg_platform_sd_unmount(void) {}
sg_sd_state_t sg_platform_sd_state(void) { return SG_SD_NONE; }
bool sg_platform_storage_lock(uint32_t t) { (void)t; return false; }
void sg_platform_storage_unlock(void) {}
int sg_vault_own_files(char (*o)[13], int c) { (void)o; (void)c; return 0; }
int sg_filewait_own_files(char (*o)[13], int c) { (void)o; (void)c; return 0; }
int sg_app_store_own_files(char (*o)[13], int c) { (void)o; (void)c; return 0; }
bool sg_cardfile_destroy(const char *path) { return remove(path) == 0; }
void esp_fill_random(void *b, size_t n) { randombytes_buf(b, n); }

uint32_t esp_rom_crc32_le(uint32_t crc, uint8_t const *b, uint32_t n)
{
    crc = ~crc;
    while (n--) {
        crc ^= *b++;
        for (int k = 0; k < 8; k++) crc = crc >> 1 ^ (crc & 1 ? 0xedb88320u : 0);
    }
    return ~crc;
}

/* ---- the flash: a write only clears bits ---- */

#define NVS_MAX 0x180000
static uint8_t s_nvs[NVS_MAX], s_keys[2 * KS_SECTOR];
static esp_partition_t P_NVS = { .type = 1, .subtype = 2, .size = 0x100000, .erase_size = 4096, .label = "nvs" };
static const esp_partition_t P_KEYS = { .type = 1, .subtype = 0x41, .size = sizeof(s_keys), .erase_size = 4096, .label = "sg_keys" };
static int s_erased, s_nvs_read_bad = -1, s_nvs_reads;
static long s_nvs_written, s_keys_touched;

const esp_partition_t *esp_partition_find_first(esp_partition_type_t t, esp_partition_subtype_t s, const char *l)
{
    (void)t; (void)s;
    return l && !strcmp(l, "nvs") ? &P_NVS : l && !strcmp(l, "sg_keys") ? &P_KEYS : NULL;
}
static uint8_t *mem(const esp_partition_t *p) { return p == &P_NVS ? s_nvs : s_keys; }
esp_err_t esp_partition_read(const esp_partition_t *p, size_t o, void *d, size_t n)
{
    if (o + n > p->size) return ESP_ERR_INVALID_SIZE;
    if (p == &P_NVS && s_nvs_reads++ == s_nvs_read_bad) return ESP_ERR_FLASH_OP_FAIL;
    memcpy(d, mem(p) + o, n);
    return ESP_OK;
}
esp_err_t esp_partition_read_raw(const esp_partition_t *p, size_t o, void *d, size_t n) { return esp_partition_read(p, o, d, n); }
esp_err_t esp_partition_write(const esp_partition_t *p, size_t o, const void *s, size_t n)
{
    if (o + n > p->size) return ESP_ERR_INVALID_SIZE;
    for (size_t i = 0; i < n; i++) mem(p)[o + i] &= ((const uint8_t *)s)[i];
    if (p == &P_NVS) s_nvs_written += (long)n; else s_keys_touched++;
    return ESP_OK;
}
esp_err_t esp_partition_write_raw(const esp_partition_t *p, size_t o, const void *s, size_t n) { return esp_partition_write(p, o, s, n); }
esp_err_t esp_partition_erase_range(const esp_partition_t *p, size_t o, size_t n)
{
    if (o + n > p->size || o % 4096 || n % 4096) return ESP_ERR_INVALID_SIZE;
    memset(mem(p) + o, 0xff, n);
    if (p == &P_NVS) s_erased += (int)(n / 4096); else s_keys_touched++;
    return ESP_OK;
}

/* ---- a start, as app_main does it ---- */

static uint8_t s_nvs0[NVS_MAX], s_keys0[sizeof(s_keys)];
static esp_err_t s_init;                /* what nvs_flash_init said */
static int s_init_erased;               /* pages it erased by itself */
static bool s_wrote;                    /* anything of ours changed the flash */

static esp_err_t nvs_up(void)
{
    s_init = nvs_flash_init();
    for (int i = 0; i < 2 && s_init != ESP_OK; i++) {
        sg_profile_nvs_failed();
        s_init = nvs_flash_init();
    }
    return s_init;
}
static sg_profile_boot_t start(void)
{
    smp_storage_release();
    nvs_flash_deinit();
    memset(&s_ks, 0, sizeof(s_ks));
    s_ks_valid = s_ks_blank = s_ks_failed = s_nvs_failed = s_dsec_other = false;
    s_ks_seq = 0;
    s_ks_sector = -1;
    s_part = NULL;
    sg_profile_wipe();
    s_pin_wrong = -1;
    s_now += 1000000;
    s_erased = 0;
    s_nvs_reads = 0;
    s_nvs_written = s_keys_touched = 0;
    sg_lock_kind_t kind = sg_profile_lock_kind();
    if (kind == SG_LOCK_KIND_UNREADABLE) nvs_up();
    s_init_erased = s_erased;
    memcpy(s_nvs0, s_nvs, sizeof(s_nvs));
    memcpy(s_keys0, s_keys, sizeof(s_keys));
    if (kind == SG_LOCK_KIND_UNREADABLE) kind = sg_profile_lock_kind();
    else {
        nvs_up();
        s_init_erased = s_erased;
        memcpy(s_nvs0, s_nvs, sizeof(s_nvs));
    }
    sg_profile_boot_t b = sg_profile_boot();
    s_wrote = memcmp(s_nvs0, s_nvs, sizeof(s_nvs)) != 0 || memcmp(s_keys0, s_keys, sizeof(s_keys)) != 0;
    return b;
}

static uint8_t noise(size_t i) { return (uint8_t)((i * 2654435761u) >> 13 ^ (i * 97u >> 3) ^ 0x3c); }
static void keys_foreign(void) { for (size_t i = 0; i < sizeof(s_keys); i++) s_keys[i] = noise(i + 77); }

/* another product's NVS, made by the NVS itself */
static void vendor_nvs(int entries)
{
    memset(s_nvs, 0xff, sizeof(s_nvs));
    smp_storage_release();
    nvs_flash_deinit();
    nvs_flash_init();
    nvs_handle_t h;
    nvs_open("storage", NVS_READWRITE, &h);
    for (int i = 0; i < entries; i++) {
        char k[16];
        uint8_t v[600];
        snprintf(k, sizeof(k), "item%d", i);
        memset(v, i, sizeof(v));
        if (nvs_set_blob(h, k, v, sizeof(v)) != ESP_OK) break;
    }
    nvs_commit(h);
    nvs_close(h);
    nvs_flash_deinit();
}
/* a page header (nvs_page.hpp): state, sequence number, version, 19 bytes, CRC of what is behind the state */
static void page_header(uint8_t *p, uint32_t state, uint32_t seq, uint8_t version)
{
    memset(p, 0xff, 32);
    memcpy(p, &state, 4);
    memcpy(p + 4, &seq, 4);
    p[8] = version;
    uint32_t crc = esp_rom_crc32_le(0xffffffff, p + 4, 24);
    memcpy(p + 28, &crc, 4);
}

enum { N_BLANK, N_NOISE, N_ZEROS, N_IMAGE, N_VENDOR, N_VENDOR_HALF, N_FIRST_PAGE, N_LAST_PAGE, N_NEW, N_NEWER, N_FULL, N_CASES };
static const char *const N_NAME[N_CASES] = {
    "blank", "random bytes", "zeros", "an app image", "another product's NVS", "another product's NVS, then random bytes",
    "random bytes in the first page only", "random bytes in the last page only", "", "one page of a newer NVS format", "every page in use, none free" };
static void nvs_put(int c)
{
    const size_t n = P_NVS.size;
    memset(s_nvs, 0xff, sizeof(s_nvs));
    if (c == N_NOISE) for (size_t i = 0; i < n; i++) s_nvs[i] = noise(i);
    if (c == N_ZEROS) memset(s_nvs, 0, n);
    if (c == N_IMAGE) for (size_t i = 0; i < n; i++) s_nvs[i] = i < 4 ? "\xe9\x05\x02\x2f"[i] : (uint8_t)(noise(i) & 0x73);
    if (c == N_VENDOR || c == N_VENDOR_HALF) vendor_nvs(40);
    if (c == N_VENDOR_HALF) for (size_t i = n / 2; i < n; i++) s_nvs[i] = noise(i);
    if (c == N_FIRST_PAGE) for (size_t i = 0; i < 4096; i++) s_nvs[i] = noise(i);
    if (c == N_LAST_PAGE) for (size_t i = n - 4096; i < n; i++) s_nvs[i] = noise(i);
    if (c == N_NEWER) {
        for (size_t i = 0; i < n; i++) s_nvs[i] = noise(i);
        memset(s_nvs + 8192, 0xff, 4096);
        page_header(s_nvs + 8192, 0xfffffffe, 3, 0xfd);     /* versions count down: 0xfe is the present one */
    }
    if (c == N_FULL) {
        /* as a partition that was cut short: no page without entries */
        vendor_nvs(100000);
        for (size_t p = 0; p < n; p += 4096) {
            bool empty = true;
            for (size_t i = 0; i < 32; i++) empty = empty && s_nvs[p + i] == 0xff;
            if (!empty) continue;
            page_header(s_nvs + p, 0xfffffffc, 9000 + (uint32_t)(p / 4096), 0xfe);
        }
    }
}

int main(int argc, char **argv)
{
    if (sodium_init() < 0) return 2;
    s_verbose = argc > 1 && !strcmp(argv[1], "-v");

    static const uint32_t SIZE[] = { 0x100000, 0x180000 };      /* the JC4880's and the Waveshare's */
    for (int s = 0; s < 2; s++) {
        P_NVS.size = SIZE[s];
        const char *board = s ? "Waveshare" : "JC4880";
        for (int c = 0; c < N_CASES; c++) {
            if (c == N_NEW) continue;
            nvs_put(c);
            keys_foreign();
            uint8_t *raw = malloc(P_NVS.size);
            memcpy(raw, s_nvs, P_NVS.size);
            sg_profile_boot_t b = start();
            esp_err_t init = s_init;
            int erased = s_init_erased;
            if (s_verbose) printf("     nvs_flash_init: 0x%x, %d page(s) erased by it\n", init, erased);
            if (c == N_NEWER || c == N_FULL) {
                bool same = memcmp(raw, s_nvs, P_NVS.size) == 0;
                CHECK(init == (c == N_NEWER ? ESP_ERR_NVS_NEW_VERSION_FOUND : ESP_ERR_NVS_NO_FREE_PAGES) && b == SG_PROFILE_UNREADABLE &&
                          !s_wrote && !s_keys_touched && same && !erased,
                      "%s, NVS: %s: it does not start (0x%x), the page, not one byte of the flash changed", board, N_NAME[c], init);
                /* erased by hand, as the text on the page's document says */
                memset(s_nvs, 0xff, sizeof(s_nvs));
                memset(s_keys, 0xff, sizeof(s_keys));
                CHECK(start() == SG_PROFILE_OPEN && s_open, "%s: after erase-flash it is a new device", board);
            } else {
                uint8_t mine[32];
                memcpy(mine, s_pmk, 32);
                bool r = init == ESP_OK && b == SG_PROFILE_OPEN;
                r = r && start() == SG_PROFILE_OPEN && memcmp(mine, s_pmk, 32) == 0 && sg_profile_pin_set("482913") == 0;
                r = r && start() == SG_PROFILE_LOCKED && sg_profile_unlock("482913") == 1 && memcmp(mine, s_pmk, 32) == 0;
                CHECK(r && erased <= 1, "%s, NVS: %s: it starts and is empty (%d page of it erased by the NVS itself): a new device, and it stays",
                      board, N_NAME[c], erased);
            }
            free(raw);
        }
    }
    P_NVS.size = 0x100000;

    /* the NVS does not read while it starts */
    int bad = 0, tried = 0, page = 0, stopped = 0;
    for (int i = 0; i < 6000; i += i < 40 || i > 250 ? 1 : 37) {
        nvs_put(N_NOISE);
        keys_foreign();
        s_nvs_read_bad = i;
        sg_profile_boot_t b = start();
        s_nvs_read_bad = -1;
        if (s_nvs_reads <= i) break;
        tried++;
        page += b == SG_PROFILE_UNREADABLE;
        /* the first key store was begun and did not come to its end: the same page */
        stopped += b == SG_PROFILE_FAILED;
        /* opening the two namespaces notes their names in an empty NVS: no record */
        bad += b == SG_PROFILE_UNREADABLE && (s_keys_touched || smp_storage_dev_count() > 0 || smp_storage_rec_count() > 0);
        sg_profile_boot_t next = start();
        if (next != SG_PROFILE_OPEN && s_verbose) printf("     read %d: %d, then %d\n", i, b, next);
        bad += next != SG_PROFILE_OPEN;
    }
    CHECK(!bad && tried > 40 && page > 5, "one read of the NVS fails, in %d places: %d times the page, the key partition untouched and no record made, %d times a first start that stops; "
          "always a new device at the next start", tried, page, stopped);

    /* a device in use */
    memset(s_nvs, 0xff, sizeof(s_nvs));
    memset(s_keys, 0xff, sizeof(s_keys));
    start();
    uint8_t mine[32];
    memcpy(mine, s_pmk, 32);
    smp_storage_save_blob("user_name", "Lab", 3);
    sg_profile_pin_set("482913");
    static uint8_t nv[NVS_MAX], ke[sizeof(s_keys)];
    memcpy(nv, s_nvs, sizeof(nv));
    memcpy(ke, s_keys, sizeof(ke));
    CHECK(start() == SG_PROFILE_LOCKED && sg_profile_unlock("482913") == 1 && !memcmp(mine, s_pmk, 32), "a device in use, for comparison");
    memcpy(s_nvs, nv, sizeof(nv));
    keys_foreign();
    CHECK(start() == SG_PROFILE_UNREADABLE && !s_wrote && !s_keys_touched, "its key partition holds other bytes: the page, nothing written");
    memcpy(s_nvs, nv, sizeof(nv));
    memcpy(s_keys, ke, sizeof(ke));
    CHECK(start() == SG_PROFILE_LOCKED && sg_profile_unlock("482913") == 1 && !memcmp(mine, s_pmk, 32), "and with its own again: the old profile");
    /* every page header of its NVS damaged: the NVS starts and is empty */
    for (int both = 0; both < 2; both++) {
        memcpy(s_nvs, nv, sizeof(nv));
        memcpy(s_keys, ke, sizeof(ke));
        for (size_t p = 0; p < P_NVS.size; p += 4096) if (s_nvs[p] != 0xff) s_nvs[p + 29] ^= 1;
        if (both) { s_keys[200] ^= 1; s_keys[KS_SECTOR + 200] ^= 1; }
        sg_profile_boot_t b = start();
        sg_profile_pin_wait_ms();               /* the count of wrong PINs is gone, too: the first wait begins */
        s_now += 31000000;
        CHECK(both ? b == SG_PROFILE_UNREADABLE && !s_keys_touched : b == SG_PROFILE_LOCKED && sg_profile_unlock("482913") == 1 && !memcmp(mine, s_pmk, 32),
              "the headers of its whole NVS damaged (it starts, 0x%x, and is empty)%s", s_init,
              both ? ", and both sectors, too: the page" : ": the second copies open the old profile");
    }
    printf("%d ok, %d failed\n%s\n", s_ok, s_failed, s_failed ? "FAIL" : "PASS");
    return s_failed != 0;
}
