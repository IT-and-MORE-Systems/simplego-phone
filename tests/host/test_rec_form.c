/**
 * SimpleGo - test_rec_form.c
 * Phone 39: the length of a sealed profile record tells nothing, and bringing
 * the old ones into the new form loses nothing. On ESP-IDF's own NVS (6.1.1,
 * with the one line the build changes), the device's smp_storage.c and its
 * sg_profile.c (included): two profiles, one of them the emergency profile
 * the other one set, with records as Phone 38 wrote them.
 *
 *   form       every length gives one of the few sizes; what is in comes out;
 *              the old form reads, also one with such a size by chance; one
 *              form is never taken for the other
 *   lengths    which kinds of record could be told by their length or by
 *              being there twice, before and after
 *   cut        the power goes at every write and erase of the flash while the
 *              records are changed (before it, half of it, after it)
 *   error      every write fails once, and the change goes on afterwards
 *   replace    the same for a record of the old form that is saved anew
 *   full       no room: everything reads as before
 *
 * test_rec_form [-v]
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include <dirent.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <direct.h>
#define mkdir(p, m) _mkdir(p)
#endif
#include "../../components/simplego_core/state/sg_profile.c"
#include "nvs_flash.h"

static int s_ok, s_failed;
static bool s_verbose;
#define CHECK(c, ...) do { if (c) { s_ok++; printf("ok   "); } else { s_failed++; printf("FAIL "); } printf(__VA_ARGS__); printf("\n"); } while (0)

/* ---- the platform (as in test_nvs_foreign.c) ---- */

int64_t esp_timer_get_time(void) { return 0; }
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

/* ---- the flash, whose power can be cut and whose writes can fail ---- */

#define NVS_SIZE (20 * 4096)
static uint8_t s_nvs[NVS_SIZE], s_keys[2 * KS_SECTOR];
static const esp_partition_t P_NVS = { .type = 1, .subtype = 2, .size = NVS_SIZE, .erase_size = 4096, .label = "nvs" };
static const esp_partition_t P_KEYS = { .type = 1, .subtype = 0x41, .size = sizeof(s_keys), .erase_size = 4096, .label = "sg_keys" };
static long s_op, s_cut = -1, s_bad = -1;
static int s_how;                       /* 0: nothing of it, 1: half, 2: all */
static bool s_dark;

const esp_partition_t *esp_partition_find_first(esp_partition_type_t t, esp_partition_subtype_t s, const char *l)
{
    (void)t; (void)s;
    return l && !strcmp(l, "nvs") ? &P_NVS : l && !strcmp(l, "sg_keys") ? &P_KEYS : NULL;
}
static uint8_t *mem(const esp_partition_t *p) { return p == &P_NVS ? s_nvs : s_keys; }
esp_err_t esp_partition_read(const esp_partition_t *p, size_t o, void *d, size_t n)
{
    if (o + n > p->size) return ESP_ERR_INVALID_SIZE;
    memcpy(d, mem(p) + o, n);
    return ESP_OK;
}
esp_err_t esp_partition_read_raw(const esp_partition_t *p, size_t o, void *d, size_t n) { return esp_partition_read(p, o, d, n); }
static size_t goes(const esp_partition_t *p, size_t n)
{
    if (p != &P_NVS) return n;
    if (s_dark) return 0;
    if (s_op++ != s_cut) return n;
    s_dark = true;
    return s_how == 0 ? 0 : s_how == 1 ? n / 2 : n;
}
static bool fails(const esp_partition_t *p) { return p == &P_NVS && s_op == s_bad && (s_op++, true); }
esp_err_t esp_partition_write(const esp_partition_t *p, size_t o, const void *s, size_t n)
{
    if (o + n > p->size) return ESP_ERR_INVALID_SIZE;
    if (fails(p)) return ESP_ERR_FLASH_OP_FAIL;
    n = goes(p, n);
    for (size_t i = 0; i < n; i++) mem(p)[o + i] &= ((const uint8_t *)s)[i];
    return ESP_OK;
}
esp_err_t esp_partition_write_raw(const esp_partition_t *p, size_t o, const void *s, size_t n) { return esp_partition_write(p, o, s, n); }
esp_err_t esp_partition_erase_range(const esp_partition_t *p, size_t o, size_t n)
{
    if (o + n > p->size) return ESP_ERR_INVALID_SIZE;
    if (fails(p)) return ESP_ERR_FLASH_OP_FAIL;
    memset(mem(p) + o, 0xff, goes(p, n));
    return ESP_OK;
}

/* a restart of the storage; the open profile's keys stay (the key store is
 * another partition and is not written here) */
static bool up(void)
{
    s_cut = s_bad = -1;
    s_dark = false;
    s_cleanup_stop = false;
    smp_storage_release();
    nvs_flash_deinit();
    return nvs_flash_init() == ESP_OK && smp_storage_init() == ESP_OK;
}

/* ---- two profiles with records of Phone 38 ---- */

/* the kinds of the board, by the length of their data; one: once per profile */
static const struct { const char *key; size_t len; bool one; } KIND[] = {
    { "user_name", 6, true }, { "hist_mk", 32, true }, { "cnt_map", 24, true }, { "tmd_idx", 11, true }, { "srv_ops", 72, true },
    { "home_relay", 215, true }, { "pq_enabled", 1, true }, { "srv_list", 2020, true }, { "own_went", 2146, true },
    { "cnt_00", 277, false }, { "peer_00", 404, false }, { "rq_00", 456, false }, { "rat_00", 518, false }, { "hand_00", 540, false },
    { "hs_00", 16, false }, { "hsr_00", 48, false }, { "ver_00", 32, false }, { "pq_00_act", 1, false }, { "pq_00_pk", 1158, false },
    { "pq_00_sk", 1763, false }, { "pq_00_ct", 1039, false }, { "obm_0001", 3000, false },
};
#define N ((int)(sizeof(KIND) / sizeof(KIND[0])))
static uint8_t s_pmk_b[32], s_krec_b[32];
static uint8_t s_v[20000], s_r[20000];

static const uint8_t *value(int k, int prof, int v)
{
    for (size_t i = 0; i < KIND[k].len; i++) s_v[i] = (uint8_t)(i * 7 + (size_t)k * 31 + (size_t)prof * 101 + (size_t)v * 3 + (i >> 8));
    if (KIND[k].len == 1) s_v[0] = (uint8_t)(1 + v);
    return s_v;
}

/* as Phone 38 stored it */
static esp_err_t old_save(const uint8_t pmk[32], const uint8_t krec[32], const char *key, const void *v, size_t n)
{
    char st[16];
    uint8_t *b = malloc(n + SG_REC_SEAL);
    esp_err_t e = rec_name_for(pmk, key, st) && seal_with(krec, st, v, n, b) == 0 ? smp_storage_rec_raw_set(st, b, n + SG_REC_SEAL) : ESP_FAIL;
    free(b);
    return e;
}

/* what is stored for key of a profile: its data and whether it is the old form; -1 not there or not opened */
static int look(const uint8_t pmk[32], const uint8_t krec[32], const char *key, uint8_t *out, size_t *n, size_t *stored)
{
    char st[16];
    uint8_t *raw = NULL, *pt;
    bool old = false;
    if (!rec_name_for(pmk, key, st) || smp_storage_rec_raw_get(st, &raw, stored) != ESP_OK) return -1;
    int rc = rec_open_with(krec, st, raw, *stored, &pt, n, &old);
    if (rc == 0) memcpy(out, pt, *n);
    free(raw);
    return rc == 0 ? old : -1;
}
static bool same(int k, int prof, int v, int *old)
{
    size_t n = 0, st = 0;
    int o = look(prof ? s_pmk_b : s_pmk, prof ? s_krec_b : s_krec, KIND[k].key, s_r, &n, &st);
    if (o > 0 && old) (*old)++;
    return o >= 0 && n == KIND[k].len && memcmp(s_r, value(k, prof, v), n) == 0;
}
static int all_there(int *old)
{
    int bad = 0;
    *old = 0;
    for (int p = 0; p < 2; p++) for (int k = 0; k < N; k++) bad += !same(k, p, 0, old);
    return bad;
}

static uint8_t s_two[NVS_SIZE];         /* the flash with both profiles, all of the old form */

static bool set_up(void)
{
    memset(s_nvs, 0xff, sizeof(s_nvs));
    memset(s_keys, 0xff, sizeof(s_keys));
    sg_profile_wipe();
    s_part = NULL;
    sg_profile_lock_kind();
    if (!up() || sg_profile_boot() != SG_PROFILE_OPEN) return false;
    if (sg_profile_calc_set("123+123") != 0 || sg_profile_emergency_set("55+66", false) != 0) return false;
    emg_rec_t r;
    uint8_t f;
    if (emg_load(&r) != 1 || entry_open(&s_ks.e[r.entry], r.entry, r.kek, s_pmk_b, &f) != 0 ||
        hkdf(s_pmk_b, "simplego-profile-record-v1", s_krec_b) != 0) return false;
    if (old_save(s_pmk, s_krec, EMG_REC, &r, sizeof(r)) != ESP_OK) return false;
    uint8_t one = 1;
    old_save(s_pmk_b, s_krec_b, NEW_REC, &one, 1);
    for (int p = 0; p < 2; p++) for (int k = 0; k < N; k++) {
        if (old_save(p ? s_pmk_b : s_pmk, p ? s_krec_b : s_krec, KIND[k].key, value(k, p, 0), KIND[k].len) != ESP_OK) return false;
    }
    memcpy(s_two, s_nvs, sizeof(s_two));
    return true;
}

/* ---- */

static void test_form(void)
{
    static uint8_t buf[24000];
    bool ok = true, few = true, mult = true, forms = true, old = true;
    size_t sizes[64];
    int ns = 0;
    for (size_t n = 1; n <= SMP_STORAGE_MAX_BLOB_SIZE; n += n < 3100 ? 1 : n + 97 > SMP_STORAGE_MAX_BLOB_SIZE && n < SMP_STORAGE_MAX_BLOB_SIZE ? SMP_STORAGE_MAX_BLOB_SIZE - n : 97) {
        size_t sz = sg_rec_size(n), len = 0;
        uint8_t *pt = NULL;
        randombytes_buf(s_v, n);
        if (sz < n + SG_REC_SEAL + SG_REC_LEN || sz % 32) mult = false;
        if (!sg_rec_size_ok(sz)) few = false;
        if (!ns || sizes[ns - 1] != sz) sizes[ns++] = sz;
        if (sg_profile_rec_seal("r0123456789abcd", s_v, n, buf) != 0 ||
            sg_profile_rec_open("r0123456789abcd", buf, sz, &pt, &len) != 0 || len != n || memcmp(pt, s_v, n) != 0) ok = false;
        /* under another name, or as the other form: refused */
        sg_profile_rec_seal("r0123456789abcd", s_v, n, buf);
        if (sg_profile_rec_open("r0123456789abce", buf, sz, &pt, &len) == 0) forms = false;
        sg_profile_rec_seal("r0123456789abcd", s_v, n, buf);
        if (open_with(s_krec, "r0123456789abcd", buf, sz, buf + ENT_NONCE) == 0) forms = false;
        /* the old form, of every length, also of one the new form has */
        seal_with(s_krec, "r0123456789abcd", s_v, n, buf);
        if (sg_profile_rec_open("r0123456789abcd", buf, n + SG_REC_SEAL, &pt, &len) != 0 || len != n || memcmp(pt, s_v, n) != 0) old = false;
    }
    CHECK(ok, "form: what goes in comes out, 1 to %d bytes", SMP_STORAGE_MAX_BLOB_SIZE);
    CHECK(few && mult && ns == 6 + 14, "form: %d sizes in all, the first six 96, 352, 608, 1216, 1824, 3072; each a multiple of 32", ns);
    CHECK(old, "form: a record of the old form reads, whatever its length");
    CHECK(forms, "form: another name or the other form does not open");
    /* a length inside that cannot be: refused, not read past the end */
    uint8_t p[56] = { 0xff, 0xff };
    size_t len;
    CHECK(!sg_rec_data(p, sizeof(p), &len) && (p[0] = 55, p[1] = 0, !sg_rec_data(p, sizeof(p), &len)) &&
          (p[0] = 54, sg_rec_data(p, sizeof(p), &len) == p + 2 && len == 54), "form: an impossible length inside is refused");
    CHECK(sg_rec_size(sizeof(emg_rec_t)) == 96, "form: the emergency calculation's record has the smallest size");
}

/* lengths that only one kind has, and of these the ones that are there twice */
static void lengths(int *own, int *twice, int *distinct)
{
    char (*names)[16] = NULL;
    int n = smp_storage_rec_list(&names);
    size_t *l = calloc((size_t)n + 1, sizeof(*l));
    for (int i = 0; i < n; i++) {
        uint8_t *raw = NULL;
        smp_storage_rec_raw_get(names[i], &raw, &l[i]);
        free(raw);
    }
    *own = *twice = *distinct = 0;
    for (int i = 0; i < n; i++) {
        int c = 0, before = 0;
        for (int j = 0; j < n; j++) {
            c += l[j] == l[i];
            before += j < i && l[j] == l[i];
        }
        if (before) continue;
        (*distinct)++;
        int kinds = 0;
        for (int k = 0; k < N; k++) kinds += KIND[k].len + SG_REC_SEAL == l[i] || sg_rec_size(KIND[k].len) == l[i];
        kinds += sizeof(emg_rec_t) + SG_REC_SEAL == l[i];
        if (kinds == 1) (*own)++;
        if (kinds == 1 && c == 2) (*twice)++;
        if (s_verbose) printf("     %5u bytes x %d, %d kind(s)\n", (unsigned)l[i], c, kinds);
    }
    free(l);
    free(names);
}

static void test_change(void)
{
    int old, own, twice, distinct;
    memcpy(s_nvs, s_two, sizeof(s_nvs));
    CHECK(up() && all_there(&old) == 0 && old == 2 * N, "two profiles, %d records of the old form, all of them read", old);
    lengths(&own, &twice, &distinct);
    CHECK(own >= 15 && twice >= 13, "before: %d different lengths, %d of them belong to one kind only, %d of these are there twice", distinct, own, twice);
    pad_records();
    int bad = all_there(&old);
    CHECK(bad == 0 && old == 0 && noted(PAD_REC), "changed: every record of both profiles has the new form and its content (%d not, %d old)", bad, old);
    size_t n, st;
    emg_rec_t r;
    CHECK(emg_load(&r) == 1 && look(s_pmk, s_krec, EMG_REC, s_r, &n, &st) == 0 && st == 96 && look(s_pmk_b, s_krec_b, NEW_REC, s_r, &n, &st) == 0 && st == 96,
          "changed: the emergency record and the other profile's mark have 96 bytes");
    lengths(&own, &twice, &distinct);
    CHECK(distinct == 6 && own <= 1, "after: %d different lengths, %d of them of one kind", distinct, own);
    s_op = 0;
    pad_records();
    long again = s_op;
    CHECK(up() && all_there(&old) == 0, "changed again: nothing happens to them (%ld flash writes: the note)", again);
}

static void cuts(bool error)
{
    long ops = 0, runs = 0, lost = 0, dead = 0, left = 0, mixed = 0;
    int old;
    for (long c = -1; c < ops; c++) for (int how = 0; how < (c < 0 || error ? 1 : 3); how++) {
        memcpy(s_nvs, s_two, sizeof(s_nvs));
        if (!up()) { dead++; continue; }
        s_op = 0;
        if (error) s_bad = c; else s_cut = c;
        s_how = how;
        pad_records();
        if (c < 0) { ops = s_op; continue; }
        runs++;
        if (!up()) { dead++; continue; }
        lost += all_there(&old);
        mixed += old > 0 && old < 2 * N;
        /* the next opening finishes it */
        if (!noted(PAD_REC)) pad_records();
        lost += all_there(&old);
        left += old != 0 || !noted(PAD_REC);
    }
    CHECK(runs > (error ? 200 : 600) && mixed > runs / 2, "%s: %ld at %ld flash operations, %ld of them in the middle", error ? "error" : "cut", runs, ops, mixed);
    CHECK(dead == 0 && lost == 0, "%s: every record is there with its content after each (%ld not, %ld without NVS)", error ? "error" : "cut", lost, dead);
    CHECK(left == 0, "%s: the next opening finishes it (%ld not)", error ? "error" : "cut", left);
}

static void test_replace(void)
{
    long runs = 0, bad = 0, later = 0;
    for (int k = 0; k < N; k++) {
        long ops = 0;
        for (long c = -1; c < ops; c++) for (int how = 0; how < (c < 0 ? 1 : 4); how++) {
            memcpy(s_nvs, s_two, sizeof(s_nvs));
            if (!up()) { bad++; continue; }
            s_op = 0;
            if (how == 3) s_bad = c; else s_cut = c;
            s_how = how;
            smp_storage_save_blob_sync(KIND[k].key, value(k, 0, 5), KIND[k].len);
            if (c < 0) { ops = s_op; continue; }
            runs++;
            if (!up()) { bad++; continue; }
            if (!same(k, 0, 0, NULL) && !same(k, 0, 5, NULL)) bad++;
            for (int i = 0; i < N; i++) if (i != k && !same(i, 0, 0, NULL)) bad++;
            if (smp_storage_save_blob_sync(KIND[k].key, value(k, 0, 6), KIND[k].len) != ESP_OK || !same(k, 0, 6, NULL)) later++;
        }
    }
    CHECK(runs > 500 && bad == 0, "replace: old or new after %ld cuts and errors, the others untouched (%ld not)", runs, bad);
    CHECK(later == 0, "replace: the next save works (%ld do not)", later);
}

static void test_full(void)
{
    int old;
    memcpy(s_nvs, s_two, sizeof(s_nvs));
    up();
    uint8_t b[1500] = { 0 };
    nvs_handle_t h;
    nvs_open("other", NVS_READWRITE, &h);
    for (int i = 0; i < 60; i++) {
        char key[8];
        snprintf(key, sizeof(key), "x%d", i);
        size_t n = sizeof(b);
        while (n > 40 && nvs_set_blob(h, key, b, n) != ESP_OK) n /= 2;
    }
    nvs_close(h);
    pad_records();
    int bad = all_there(&old);
    CHECK(bad == 0 && old > 0 && !noted(PAD_REC), "full: no room to change them all, everything reads (%d of the old form left)", old);
    CHECK(up() && all_there(&old) == 0, "full: also after a restart");
}

int main(int argc, char **argv)
{
    s_verbose = argc > 1 && !strcmp(argv[1], "-v");
    if (sodium_init() < 0) return 2;
    if (!set_up()) { printf("FAIL the two profiles are not made\n"); return 1; }
    test_form();
    test_change();
    cuts(false);
    cuts(true);
    test_replace();
    test_full();
    printf("%s (%d ok, %d failed)\n", s_failed ? "FAIL" : "PASS", s_ok, s_failed);
    return s_failed != 0;
}
