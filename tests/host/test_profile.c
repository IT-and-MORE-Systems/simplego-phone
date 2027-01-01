/**
 * SimpleGo - test_profile.c
 * Phone 37: the key store with a calculation, a PIN or neither
 * (components/simplego_core/state/sg_profile.c, included here so that a
 * restart can clear its state), on a partition of two sectors in memory whose
 * power can be cut in the middle of any erase or write, and an NVS in memory.
 *
 * Phone 38, "what cannot be read is not empty": every read fails once or
 * always, every byte of the store and of what stands beside it is wrong, the
 * NVS loses an entry or everything, the power goes at every write. Counted
 * are starts that open without the question, and stores that are lost.
 *
 *   test_profile [-report]     -report: the table only, no failure (for the
 *                              numbers of older code: -DPROFILE_C="...")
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
#ifndef PROFILE_C
#define PROFILE_C "../../components/simplego_core/state/sg_profile.c"
#endif
#include PROFILE_C
#ifndef KS_SIDE_OFF                     /* the store before Phone 38 */
#define OLD_CODE 1
#define SG_PROFILE_UNREADABLE (-2)
#define SG_LOCK_KIND_UNREADABLE 3
#define KS_SIDE_OFF 1024
#define MAKING_KEY "ks_new"
#define KIND_KEY "lock_k"
#endif

static int s_ok, s_failed;
#define CHECK(c, ...) do { if (c) { s_ok++; printf("ok   "); } else { s_failed++; printf("FAIL "); } printf(__VA_ARGS__); printf("\n"); } while (0)

/* ---- time, randomness, memory ---- */
static int64_t s_now;
int64_t esp_timer_get_time(void) { return s_now; }
int sg_entropy_fill(void *b, size_t n) { randombytes_buf(b, n); return SG_ENTROPY_OK; }
sg_arena_user_t sg_mem_arena_holder(void) { return (sg_arena_user_t)0; }
const char *sg_mem_arena_user_name(sg_arena_user_t u) { (void)u; return "-"; }
bool sg_mem_arena_reclaim(sg_arena_user_t w, uint32_t ms) { (void)w; (void)ms; return true; }
size_t heap_caps_get_largest_free_block(uint32_t c) { (void)c; return 0; }
int sg_sha256(const uint8_t *in, size_t n, uint8_t out[32]) { return crypto_hash_sha256(out, in, n); }
int sg_hkdf_sha256(const uint8_t *salt, size_t sl, const uint8_t *ikm, size_t il, const uint8_t *info, size_t nl,
                   uint8_t *out, size_t ol)
{
    (void)salt; (void)sl;
    uint8_t prk[32], z[32] = { 0 }, t[128];
    crypto_auth_hmacsha256(prk, ikm, il, z);
    memcpy(t, info, nl);
    t[nl] = 1;
    crypto_auth_hmacsha256(out, t, nl + 1, prk);
    return ol == 32 ? 0 : -1;
}

/* ---- the partition ---- */
static uint8_t s_flash[2 * KS_SECTOR];
static const esp_partition_t s_ks_part = { sizeof(s_flash) };
static int s_ops, s_cut = -1;           /* the power goes in the middle of operation s_cut */
static bool s_dead;
static int s_reads, s_read_bad = -1;    /* this read of the flash fails, -2: every one */
static int s_bad_sector = -1;           /* a sector that never answers */
static const char *s_find = NULL;       /* "": no such partition (the store is in the NVS) */
const esp_partition_t *esp_partition_find_first(int t, int s, const char *l) { (void)t; (void)s; (void)l; return s_find ? NULL : &s_ks_part; }
esp_err_t esp_partition_read(const esp_partition_t *p, size_t o, void *d, size_t n)
{
    (void)p;
    if (s_dead || s_read_bad == -2 || s_reads++ == s_read_bad || (int)(o / KS_SECTOR) == s_bad_sector) return -1;
    memcpy(d, s_flash + o, n);
    return ESP_OK;
}
static size_t op(size_t n)
{
    if (s_dead) return 0;
    if (s_ops++ == s_cut) {
        s_dead = true;
        return n / 2;
    }
    return n;
}
esp_err_t esp_partition_write(const esp_partition_t *p, size_t o, const void *s, size_t n)
{
    (void)p;
    memcpy(s_flash + o, s, op(n));
    return s_dead ? -1 : ESP_OK;
}
esp_err_t esp_partition_erase_range(const esp_partition_t *p, size_t o, size_t n)
{
    (void)p;
    memset(s_flash + o, 0xff, op(n));
    return s_dead ? -1 : ESP_OK;
}

/* ---- NVS: device keys plain, records sealed as on the device ---- */
typedef struct { char k[17]; uint8_t v[500]; size_t n; } kv_t;
static kv_t s_nvs[64];
static kv_t *kv(const char *k, bool make)
{
    for (int i = 0; i < 64; i++) if (s_nvs[i].k[0] && strcmp(s_nvs[i].k, k) == 0) return &s_nvs[i];
    for (int i = 0; make && i < 64; i++) if (!s_nvs[i].k[0]) { snprintf(s_nvs[i].k, 17, "%s", k); return &s_nvs[i]; }
    return NULL;
}
static bool dev_key(const char *k)
{
    static const char *const d[] = { DEV_SECRET_KEY, PIN_WRONG_KEY, KIND_KEY, MAKING_KEY, "ks", "ks2", "dev_s2", "tr_mode", "tz_offset" };
    for (size_t i = 0; i < sizeof(d) / sizeof(d[0]); i++) if (!strcmp(k, d[i])) return true;
    return false;
}
esp_err_t smp_storage_rec_raw_set(const char *k, const void *v, size_t n)
{
    if (s_dead || n > sizeof(s_nvs[0].v)) return -1;
    if (s_ops++ == s_cut) s_dead = true;                /* a record is written whole or not at all */
    if (s_dead) return -1;
    kv_t *e = kv(k, true);
    memcpy(e->v, v, n);
    e->n = n;
    return ESP_OK;
}
static int s_load_err;                  /* the NVS does not answer */
static int s_loads, s_load_bad = -1;    /* this load fails, for good in this start (the storage has read it again itself) */
static char s_load_key[17];             /* and with it every load of the same key */
void smp_storage_replace(const char *k) { (void)k; }
static bool s_nvs_down;                 /* nvs_flash_init did not come up */
static int count(bool dev)
{
    if (s_load_err || s_nvs_down) return -1;
    for (int i = 0; i < 64; i++) if (s_nvs[i].k[0] && dev_key(s_nvs[i].k) == dev) return 1;
    return 0;
}
int smp_storage_rec_count(void) { return count(false); }
int smp_storage_dev_count(void) { return count(true); }
static int s_settled;
bool sg_transport_mode_settle(void) { s_settled++; return true; }
esp_err_t smp_storage_save_blob(const char *k, const void *v, size_t n)
{
    if (dev_key(k)) return smp_storage_rec_raw_set(k, v, n);
    char st[16];
    uint8_t b[sizeof(s_nvs[0].v)];
    if (sg_rec_size(n) > sizeof(b) || !sg_profile_rec_name(k, st) || sg_profile_rec_seal(st, v, n, b) != 0) return -1;
    return smp_storage_rec_raw_set(st, b, sg_rec_size(n));
}
esp_err_t smp_storage_save_blob_sync(const char *k, const void *v, size_t n)
{
#ifndef OLD_CODE
    if (s_load_key[0] && !strcmp(s_load_key, k)) return 0x103;          /* what does not read is not replaced */
#endif
    return smp_storage_save_blob(k, v, n);
}
esp_err_t smp_storage_load_blob(const char *k, void *v, size_t cap, size_t *n)
{
    char st[16];
    if (s_load_err) return s_load_err;
    if (s_loads++ == s_load_bad) snprintf(s_load_key, sizeof(s_load_key), "%s", k);
    if (s_load_key[0] && !strcmp(s_load_key, k)) return ESP_ERR_NO_MEM;
    if (!dev_key(k) && !sg_profile_rec_name(k, st)) return -1;
    kv_t *e = kv(dev_key(k) ? k : st, false);
    if (!e) return ESP_ERR_NVS_NOT_FOUND;
    if (dev_key(k)) {
        if (e->n > cap) return -1;
        memcpy(v, e->v, e->n);
        *n = e->n;
        return ESP_OK;
    }
    uint8_t b[sizeof(e->v)], *pt;
    size_t len;
    memcpy(b, e->v, e->n);
    if (sg_profile_rec_open(st, b, e->n, &pt, &len) != 0 || len > cap) return -1;
    memcpy(v, pt, len);
    *n = len;
    return ESP_OK;
}
bool smp_storage_exists(const char *k)
{
    char st[16];
    return s_load_err || (dev_key(k) ? kv(k, false) != NULL : sg_profile_rec_name(k, st) && kv(st, false));
}
esp_err_t smp_storage_delete(const char *k)
{
    char st[16];
    kv_t *e = dev_key(k) ? kv(k, false) : sg_profile_rec_name(k, st) ? kv(st, false) : NULL;
    if (e && s_ops++ == s_cut) s_dead = true;
    if (s_dead) return -1;
    if (e) memset(e, 0, sizeof(*e));
    return ESP_OK;
}
esp_err_t smp_storage_init(void) { return s_nvs_down ? -1 : ESP_OK; }
bool smp_storage_sd_available(void) { return false; }
esp_err_t smp_storage_rec_raw_get(const char *s, uint8_t **o, size_t *l) { (void)s; (void)o; (void)l; return -1; }
esp_err_t smp_storage_rec_raw_erase(const char *s)
{
    kv_t *e = kv(s, false);
    if (e && s_ops++ == s_cut) s_dead = true;
    if (s_dead) return -1;
    if (e) memset(e, 0, sizeof(*e));
    return ESP_OK;
}
esp_err_t smp_storage_rec_change(const char *s, bool (*fn)(const char *, uint8_t *, size_t, uint8_t **, size_t *, void *), void *c)
{
    (void)s; (void)fn; (void)c;
    return ESP_OK;                      /* test_rec_form.c, on ESP-IDF's own NVS */
}
int smp_storage_rec_list(char (**n)[16]) { *n = NULL; return 0; }
int smp_storage_plain_list(char (**n)[16]) { *n = NULL; return 0; }
esp_err_t smp_storage_plain_get(const char *k, uint8_t **o, size_t *l) { (void)k; (void)o; (void)l; return -1; }
esp_err_t smp_storage_plain_erase(const char *k) { (void)k; return ESP_OK; }
void storage_get_display_name(char *b, size_t n) { snprintf(b, n, "Lab"); }
bool storage_has_display_name(void) { return true; }
bool sg_platform_storage_lock(uint32_t t) { (void)t; return false; }
void sg_platform_storage_unlock(void) { }
int sg_vault_own_files(char (*o)[13], int c) { (void)o; (void)c; return 0; }
int sg_filewait_own_files(char (*o)[13], int c) { (void)o; (void)c; return 0; }
int sg_app_store_own_files(char (*o)[13], int c) { (void)o; (void)c; return 0; }
bool sg_cardfile_destroy(const char *path) { return remove(path) == 0; }

/* the device off and on: the RAM is gone, flash and NVS stay, and with
 * keep_faults what does not answer */
static sg_profile_boot_t restart_as(bool keep_faults)
{
    if (!keep_faults) {
        s_read_bad = s_bad_sector = s_load_bad = -1;
        s_load_err = 0;
        s_nvs_down = false;
        s_load_key[0] = '\0';
    }
    s_reads = s_loads = 0;
    s_cleanup_pending = false;
#ifndef OLD_CODE
    s_ks_blank = s_ks_failed = s_nvs_failed = false;
    s_dsec_other = false;
#endif
    memset(&s_ks, 0, sizeof(s_ks));
    s_ks_valid = false;
    s_ks_seq = 0;
    s_ks_sector = -1;
    s_part = NULL;
    sg_profile_wipe();
    s_pin_wrong = -1;
    s_pin_wait_from = 0;
    s_dead = false;
    s_cut = -1;
    s_ops = 0;
    s_now += 1000000;
    return sg_profile_boot();
}
static sg_profile_boot_t restart(void) { return restart_as(false); }

static uint8_t s_mine[32];              /* the first profile's master key */
static bool mine(void) { return s_open && memcmp(s_pmk, s_mine, 32) == 0; }

/* what opens after a restart: 'n' by itself, 'p' this PIN, 0 nothing */
static bool opens(const char *with)
{
    sg_profile_boot_t b = restart();
    if (!with) return b == SG_PROFILE_OPEN && mine();
    if (b != SG_PROFILE_LOCKED) return false;
    s_now += 301000000;                 /* past any wait */
    return sg_profile_unlock(with) == 1 && mine();
}

/* ---- what cannot be read is not empty (Phone 38) ---- */

static const char *const LOCK[] = { NULL, "482913", "123+123" };
static const char *const LOCK_NAME[] = { "no lock", "a PIN", "the calculator" };
static uint8_t s_fl0[sizeof(s_flash)];
static kv_t s_nv0[64];
static ks_t s_ks0;
static uint8_t s_ds0[32];
static long s_runs, s_open_free, s_gone, s_quiet;
static long s_t_runs, s_t_open, s_t_gone;

/* a device in use with this lock. today: as an older firmware left it, one
 * copy in this sector, nothing beside it and no note in the NVS */
static void device(int lock, bool today, int sector)
{
    memset(s_flash, 0xff, sizeof(s_flash));
    memset(s_nvs, 0, sizeof(s_nvs));
    restart();
    memcpy(s_mine, s_pmk, 32);
    uint8_t name[4] = "Lab";
    smp_storage_save_blob("user_name", name, 4);
    if (lock == 1) sg_profile_pin_set(LOCK[1]);
    if (lock == 2) sg_profile_calc_set(LOCK[2]);
    if (today) {
        ks_frame_t f;
        memcpy(&f, s_flash, sizeof(f));
        if (!frame_ok(&f)) memcpy(&f, s_flash + KS_SECTOR, sizeof(f));
        memset(s_flash, 0xff, sizeof(s_flash));
        memcpy(s_flash + sector * KS_SECTOR, &f, sizeof(f));
        for (int i = 0; i < 64; i++) if (!strcmp(s_nvs[i].k, KIND_KEY)) memset(&s_nvs[i], 0, sizeof(s_nvs[i]));
    }
    s_ks0 = s_ks;
    memcpy(s_ds0, kv(DEV_SECRET_KEY, false)->v, 32);
    memcpy(s_fl0, s_flash, sizeof(s_flash));
    memcpy(s_nv0, s_nvs, sizeof(s_nvs));
}
static void put_back(void)
{
    s_read_bad = s_bad_sector = s_load_bad = -1;
    s_load_err = 0;
    s_nvs_down = false;
    s_load_key[0] = '\0';
    memcpy(s_flash, s_fl0, sizeof(s_flash));
    memcpy(s_nvs, s_nv0, sizeof(s_nvs));
}

/* the next start with everything answering: the old lock is there with its
 * store and its device secret, so it opens the old profile */
static bool kept(int lock)
{
    sg_profile_boot_t b = restart();
    if (lock ? b != SG_PROFILE_LOCKED : b != SG_PROFILE_OPEN || !mine()) return false;
    return s_ks_valid && memcmp(&s_ks, &s_ks0, sizeof(s_ks)) == 0 &&
           s_dsec_ok && memcmp(s_dsec, s_ds0, 32) == 0;
}

/* a start with something wrong, then a good one. can_be_kept: a good copy of
 * everything is still there */
static void faulty(int lock, bool can_be_kept)
{
    static uint8_t fl[sizeof(s_flash)];
    static kv_t nv[64];
    memcpy(fl, s_flash, sizeof(fl));
    memcpy(nv, s_nvs, sizeof(nv));
    sg_profile_boot_t b = restart_as(true);
    s_runs++;
    if (b == SG_PROFILE_OPEN && (lock || !mine())) s_open_free++;
    if (b == SG_PROFILE_UNREADABLE) s_quiet++;
    if (can_be_kept) {
        if (!kept(lock)) s_gone++;
    } else if (memcmp(fl, s_flash, sizeof(fl)) != 0 || memcmp(nv, s_nvs, sizeof(nv)) != 0) {
        s_gone++;                       /* nothing to be saved: then nothing is touched either */
    }
}
/* the table: one line per fault, over every kind of device and lock */
enum { ROWS = 11 };
static struct { const char *what; long runs, open, gone; } s_row[ROWS];
static void row(const char *dev, int lock, const char *what)
{
    int i = 0;
    while (i < ROWS - 1 && s_row[i].what && s_row[i].what != what) i++;
    s_row[i].what = what;
    s_row[i].runs += s_runs;
    s_row[i].open += s_open_free;
    s_row[i].gone += s_gone;
#ifndef OLD_CODE
    if (s_open_free || s_gone) printf("     %s, %s, %s: %ld opened, %ld lost\n", dev, LOCK_NAME[lock], what, s_open_free, s_gone);
#else
    (void)dev; (void)lock; (void)LOCK_NAME;
#endif
    s_t_runs += s_runs;
    s_t_open += s_open_free;
    s_t_gone += s_gone;
    s_runs = s_open_free = s_gone = 0;
}

static void unreadable_all(bool report)
{
    for (int kind = 0; kind < 3; kind++) {
        /* 0, 1: a device of today, its store in this sector; 2: after its first start with this firmware */
        const char *dev = kind == 2 ? "after the first start" : kind ? "of today, in sector 1" : "of today, in sector 0";
        for (int lock = 0; lock < 3; lock++) {
            device(lock, kind != 2, kind == 1);
            if (kind == 2) {
                restart();
                memcpy(s_fl0, s_flash, sizeof(s_flash));
                memcpy(s_nv0, s_nvs, sizeof(s_nvs));
            }
            int reads = 60, loads = 30;
            for (int i = 0; i < reads; i++) { put_back(); s_read_bad = i; faulty(lock, true); }
            row(dev, lock, "one flash read fails");
            put_back(); s_read_bad = -2; faulty(lock, true);
            row(dev, lock, "every flash read fails");
            for (int s = 0; s < 2; s++) { put_back(); s_bad_sector = s; faulty(lock, true); }
            row(dev, lock, "one sector does not answer");
            for (int i = 0; i < loads; i++) { put_back(); s_load_bad = i; faulty(lock, true); }
            row(dev, lock, "one NVS read fails (no memory)");
            put_back(); s_load_err = ESP_ERR_NO_MEM; faulty(lock, true);
            row(dev, lock, "every NVS read fails");
            put_back(); s_nvs_down = true; s_load_err = 0x103; faulty(lock, true);
            row(dev, lock, "the NVS does not start");
            bool two = kind == 2;
            for (int s = 0; s < 2; s++) {
                for (size_t o = 0; o < sizeof(ks_frame_t) + 72; o++) {
                    size_t at = (size_t)s * KS_SECTOR + (o < sizeof(ks_frame_t) ? o : KS_SIDE_OFF + o - sizeof(ks_frame_t));
                    put_back();
                    if (!two && s != (kind == 1)) continue;             /* the blank one */
                    s_flash[at] ^= (uint8_t)(1u << (o % 8));
                    faulty(lock, two || o >= sizeof(ks_frame_t));
                }
            }
            row(dev, lock, "one bit wrong, at every byte of the store");
            for (int i = 0; i < 64; i++) {
                put_back();
                if (!s_nvs[i].k[0]) continue;
                bool secret = !strcmp(s_nvs[i].k, DEV_SECRET_KEY);
                memset(&s_nvs[i], 0, sizeof(s_nvs[i]));
                faulty(lock, two || !secret);
            }
            row(dev, lock, "the NVS dropped one entry");
            put_back(); memset(s_nvs, 0, sizeof(s_nvs)); faulty(lock, two);
            row(dev, lock, "the NVS was erased");
            put_back(); memset(s_flash, 0xff, sizeof(s_flash)); faulty(lock, false);
            row(dev, lock, "the key partition is blank");
            put_back(); s_flash[100] ^= 1; s_flash[KS_SECTOR + 100] ^= 1; faulty(lock, false);
            row(dev, lock, "both copies damaged");
        }
    }
    printf("     %-46s %7s %9s %7s\n", "at one start", "starts", "opened", "lost");
    for (int i = 0; i < ROWS && s_row[i].what; i++) {
        printf("     %-46s %7ld %9ld %7ld\n", s_row[i].what, s_row[i].runs, s_row[i].open, s_row[i].gone);
    }
    printf("%s   %ld starts with something wrong: %ld opened without the question, %ld lost the old profile or wrote over it\n",
           report || (!s_t_open && !s_t_gone) ? "ok" : "FAIL", s_t_runs, s_t_open, s_t_gone);
    if (s_t_open || s_t_gone) s_failed += !report;
    else s_ok++;
}

#ifndef OLD_CODE
/* both sectors hold the present store, whole */
static bool both_same(void)
{
    ks_frame_t f;
    memcpy(&f, s_flash, sizeof(f));
    return frame_ok(&f) && memcmp(&f.ks, &s_ks, sizeof(s_ks)) == 0 && memcmp(s_flash, s_flash + KS_SECTOR, KS_SECTOR) == 0;
}
static bool in_flash(const void *p, size_t n)
{
    for (size_t i = 0; i + n <= sizeof(s_flash); i++) if (memcmp(s_flash + i, p, n) == 0) return true;
    return false;
}

static void two_copies(void)
{
    /* the first start of a new device, cut at every step: it goes on as a new
     * one, and what it then stores is not lost to a second beginning */
    int bad = 0, cut = 0;
    for (; cut < 60; cut++) {
        memset(s_flash, 0xff, sizeof(s_flash));
        memset(s_nvs, 0, sizeof(s_nvs));
        restart();                      /* only for the clean state */
        memset(s_flash, 0xff, sizeof(s_flash));
        memset(s_nvs, 0, sizeof(s_nvs));
        s_ks_valid = false; s_ks_seq = 0; s_ks_sector = -1;
        sg_profile_wipe();
        s_dead = false; s_ops = 0; s_cut = cut;
        sg_profile_boot();
        bool over = !s_dead;
        bad += restart() != SG_PROFILE_OPEN || !both_same() || kv(MAKING_KEY, false) != NULL;
        memcpy(s_mine, s_pmk, 32);
        bad += restart() != SG_PROFILE_OPEN || !mine();
        if (over) break;
    }
    CHECK(!bad && cut > 5 && cut < 60, "the very first start, cut at each of %d steps: a new device after it, and then it stays", cut);

    /* the first start after the update, cut at every step */
    bad = 0;
    int steps = 0;
    for (int lock = 0; lock < 3; lock++) {
        for (int sector = 0; sector < 2; sector++) {
            device(lock, true, sector);
            for (cut = 0; cut < 60; cut++) {
                put_back();
                s_ks_valid = false; s_ks_seq = 0; s_ks_sector = -1;
                sg_profile_wipe();
                s_dead = false; s_ops = 0; s_cut = cut;
                sg_profile_boot();
                bool over = !s_dead;
                bad += !kept(lock) || !both_same();
                if (over) break;
            }
            steps += cut;
        }
    }
    CHECK(!bad && steps > 24, "a device of today gets its second copies, cut at each of %d steps: the old lock, two good copies", steps);
    device(1, true, 0);
    CHECK(kept(1) && both_same() && opens(LOCK[1]), "and its PIN opens the old profile");

    /* a changed lock: the old one is nowhere, also after a cut */
    bad = 0;
    for (cut = 0; cut < 60; cut++) {
        device(1, false, 0);
        restart();
        s_now += 301000000;
        sg_profile_unlock(LOCK[1]);
        uint8_t salt[16];
        memcpy(salt, s_ks.e[primary_of_slot(slot_of(s_entry))].salt, 16);
        s_ops = 0; s_cut = cut;
        int rc = sg_profile_pin_set("77001");
        bool over = !s_dead;
        restart();
        bad += !s_ks_valid || !both_same();
        bool old = memcmp(salt, s_ks.e[0].salt, 16) == 0 || memcmp(salt, s_ks.e[2].salt, 16) == 0;
        bad += in_flash(salt, 16) != old || (rc == 0 && old);
        if (over) break;
    }
    CHECK(!bad && cut > 5 && cut < 60, "the PIN changed, cut at each of %d steps: after the next start both sectors carry the present store, "
          "the replaced one is in neither", cut);

    /* the NVS does not come up: the calculator opens nothing, or the profile
     * would be open without a record */
    device(2, false, 0);
    s_nvs_down = true;
    CHECK(restart_as(true) == SG_PROFILE_LOCKED && sg_profile_unlock(LOCK[2]) == -1 && !s_open, "no NVS: the calculator only calculates");
    s_nvs_down = false;

    /* what stands there meanwhile */
    device(2, false, 0);
    restart();
    memcpy(s_fl0, s_flash, sizeof(s_flash));
    s_flash[100] ^= 1; s_flash[KS_SECTOR + 100] ^= 1;
    CHECK(restart() == SG_PROFILE_LOCKED && sg_profile_lock_kind() == SG_LOCK_KIND_CALC && !s_ks_valid,
          "the calculator's store unreadable: the calculator stands there");
    CHECK(sg_profile_unlock(LOCK[2]) != 1 && !s_open && sg_profile_unlock("1+1") != 1, "and only calculates");
    memcpy(s_flash, s_fl0, sizeof(s_flash));
    CHECK(sg_profile_unlock(LOCK[2]) == 1 && mine(), "until the store answers again: then the calculation opens it, without a restart");
    device(2, false, 0);
    memset(s_flash, 0xff, sizeof(s_flash));
    CHECK(restart() == SG_PROFILE_LOCKED && sg_profile_lock_kind() == SG_LOCK_KIND_CALC, "the partition blank: the note in the NVS says calculator");
    device(1, false, 0);
    s_flash[100] ^= 1; s_flash[KS_SECTOR + 100] ^= 1;
    CHECK(restart() == SG_PROFILE_UNREADABLE && sg_profile_lock_kind() == SG_LOCK_KIND_UNREADABLE, "the PIN's store unreadable: the page, and it counts as locked");
    device(0, false, 0);
    s_flash[100] ^= 1; s_flash[KS_SECTOR + 100] ^= 1;
    CHECK(restart() == SG_PROFILE_UNREADABLE, "no lock, the store unreadable: the page");

    /* an older firmware made a new secret over the old one, and its user came back */
    device(1, false, 0);
    kv(DEV_SECRET_KEY, false)->v[3] ^= 0x55;
    CHECK(opens(LOCK[1]) && memcmp(kv(DEV_SECRET_KEY, false)->v, s_ds0, 32) == 0,
          "another secret in the NVS: the copy beside the store opens the profile, and then replaces it");
    /* wrong PINs are not counted while nothing can be checked */
    device(1, false, 0);
    restart();
    sg_profile_wipe();
    s_read_bad = -2; s_load_err = ESP_ERR_NO_MEM;
    CHECK(sg_profile_unlock(LOCK[1]) == -1, "no device secret at the unlock: an error, not a wrong PIN");
    s_read_bad = -1; s_load_err = 0;
    s_now += 301000000;
    CHECK(sg_profile_unlock(LOCK[1]) == 1 && mine() && s_pin_wrong == 0, "and the PIN opens it a moment later");
    /* a PIN's count that is gone */
    memset(kv(PIN_WRONG_KEY, false), 0, sizeof(kv_t));
    CHECK(restart() == SG_PROFILE_LOCKED && sg_profile_pin_wait_ms() == 30000, "the count of wrong PINs is gone: the first wait");
    s_now += 30000000;
    CHECK(sg_profile_pin_wait_ms() == 0 && sg_profile_unlock(LOCK[1]) == 1, "which ends");
    /* the emergency calculation */
    device(2, false, 0);
    restart();
    sg_profile_unlock(LOCK[2]);
    sg_profile_emergency_set("55+66", true);
    ks_t was = s_ks;
    char st[16];
    sg_profile_rec_name(EMG_REC, st);
    kv_t emg = *kv(st, false);
    kv(st, false)->v[30] ^= 1;
    CHECK(sg_profile_emergency_is_set() && sg_profile_emergency_set("77+88", true) == -1 && sg_profile_calc_off(true) == -1 &&
              memcmp(&was, &s_ks, sizeof(was)) == 0, "its record unreadable: it counts as set, the other slot is not touched");
    *kv(st, false) = emg;
    CHECK(sg_profile_emergency_erases() && sg_profile_calc_off(true) == 0, "readable again: it can be switched off");
    CHECK(s_settled > 0, "the transport mode was written down before the copies");

    /* the emergency calculation with "erase", cut at every step: the other
     * profile's keys go, and the note that its records and files have to go
     * is there. Before, a cut could leave them for ever. */
    bad = 0;
    for (cut = 0; cut < 60; cut++) {
        device(2, false, 0);
        restart();
        sg_profile_unlock(LOCK[2]);
        sg_profile_emergency_set("55+66", true);
        restart();
        s_ops = 0; s_cut = cut;
        sg_profile_unlock("55+66");
        bool over = !s_dead;
        restart();
        bad += sg_profile_unlock("55+66") != 1 || mine() || !noted(CLEANUP_REC) || s_entry_flags & EF_ERASE_OTHER;
        restart();
        bad += sg_profile_unlock(LOCK[2]) != 0;
        if (over) break;
    }
    CHECK(!bad && cut > 5 && cut < 60, "the emergency erase, cut at each of %d steps: the keys are gone, the clean-up is noted", cut);
    /* cut right behind the note; the mode is then set to "keep closed" */
    device(2, false, 0);
    restart();
    sg_profile_unlock(LOCK[2]);
    sg_profile_emergency_set("55+66", true);
    restart();
    s_ops = 0; s_cut = 1;
    sg_profile_unlock("55+66");
    restart();
    bool still = sg_profile_unlock(LOCK[2]) == 1 && mine() && sg_profile_emergency_set_mode(false) == 0;
    restart();
    CHECK(still && sg_profile_unlock("55+66") == 1 && !noted(CLEANUP_REC), "a note without its erase goes when the mode becomes \"keep closed\"");
    restart();
    CHECK(sg_profile_unlock(LOCK[2]) == 1 && mine(), "and the first profile is there");
    device(2, false, 0);
    restart();
    sg_profile_unlock(LOCK[2]);
    sg_profile_emergency_set("55+66", true);
    CHECK(sg_profile_calc_off(true) == 0 && noted(CLEANUP_REC), "switched off with erase: noted as well");

    /* a board without the partition: the store in the NVS, twice */
    s_find = "";
    memset(s_nvs, 0, sizeof(s_nvs));
    CHECK(restart() == SG_PROFILE_OPEN && kv("ks", false) && kv("ks2", false) && kv("dev_s2", false), "no key partition: both copies in the NVS");
    memcpy(s_mine, s_pmk, 32);
    static const char *const drop[] = { "ks", "ks2", "dev_s", "dev_s2" };
    bad = 0;
    for (int i = 0; i < 4; i++) {
        memset(kv(drop[i], false), 0, sizeof(kv_t));
        bad += restart() != SG_PROFILE_OPEN || !mine() || !kv(drop[i], false);
    }
    CHECK(!bad, "one of them dropped: the profile is there, the copy comes back");
    memset(kv("ks", false), 0, sizeof(kv_t));
    memset(kv("ks2", false), 0, sizeof(kv_t));
    CHECK(restart() == SG_PROFILE_UNREADABLE && !kv("ks", false), "both dropped: not a new device");
    s_find = NULL;
}
#endif

#ifndef OLD_CODE
/* ---- a board that had another firmware ---- */

enum { PATTERNS = 9 };
static const char *const PATTERN[PATTERNS] = { "random bytes", "zeros", "an app image", "text", "few bytes, the rest blank", "the first sector only",
                                               "the second sector only", "an ESP-IDF NVS page", "bytes behind the store's place only" };
static void foreign_put(int p)
{
    memset(s_flash, 0xff, sizeof(s_flash));
    for (size_t i = 0; i < sizeof(s_flash); i++) {
        uint8_t b = (uint8_t)((i * 2654435761u) >> 11 ^ (i * 97u >> 3) ^ 0x3c);
        if (p == 0) s_flash[i] = b;
        else if (p == 1) s_flash[i] = 0;
        else if (p == 2) s_flash[i] = i % KS_SECTOR < 4 ? "\xe9\x05\x02\x2f"[i % KS_SECTOR] : (uint8_t)(b & 0x73);
        else if (p == 3) s_flash[i] = (uint8_t)"The quick brown fox jumps over the lazy dog. "[i % 45];
        else if (p == 4) { if (i % KS_SECTOR < 64) s_flash[i] = b; }
        else if (p == 5) { if (i < KS_SECTOR) s_flash[i] = b; }
        else if (p == 6) { if (i >= KS_SECTOR) s_flash[i] = b; }
        else if (p == 7) { if (i % KS_SECTOR < 32) s_flash[i] = (uint8_t)"\xfe\xff\xff\xff\x07\x00\x00\x00\xfe"[i % KS_SECTOR < 9 ? i % KS_SECTOR : 1]; else if (i % KS_SECTOR < 900) s_flash[i] = b; }
        else if (i % KS_SECTOR > 3000 && i % KS_SECTOR < 3100) s_flash[i] = b;
    }
    memset(s_nvs, 0, sizeof(s_nvs));
}
static void keep_state(void)
{
    memcpy(s_fl0, s_flash, sizeof(s_flash));
    memcpy(s_nv0, s_nvs, sizeof(s_nvs));
}
static bool untouched(void) { return !memcmp(s_fl0, s_flash, sizeof(s_flash)) && !memcmp(s_nv0, s_nvs, sizeof(s_nvs)); }
/* a start that leaves everything as it is and shows the page */
static bool strict(bool keep_faults)
{
    keep_state();
    bool r = restart_as(keep_faults) == SG_PROFILE_UNREADABLE && !s_open && untouched();
    return r && sg_profile_lock_kind() == SG_LOCK_KIND_UNREADABLE && untouched();
}

static void foreign(void)
{
    int bad = 0;
    for (int p = 0; p < PATTERNS; p++) {
        foreign_put(p);
        bool r = restart() == SG_PROFILE_OPEN && both_same() && sg_profile_lock_kind() == SG_LOCK_KIND_NONE;
        memcpy(s_mine, s_pmk, 32);
        r = r && opens(NULL) && sg_profile_pin_set(LOCK[1]) == 0 && opens(LOCK[1]);
        if (!r) printf("     %s\n", PATTERN[p]);
        bad += !r;
    }
    CHECK(!bad, "other bytes in the key partition, nothing of ours in the NVS: a new device, %d kinds of bytes", PATTERNS);

    static const char *const TRACE[] = { "dev_s", "dev_s2", KIND_KEY, "tr_mode", PIN_WRONG_KEY, "ks", "r0123456789abcd" };
    bad = 0;
    for (int p = 0; p < PATTERNS; p++) {
        for (size_t t = 0; t < sizeof(TRACE) / sizeof(TRACE[0]); t++) {
            foreign_put(p);
            uint8_t v[32] = { 1 };
            smp_storage_rec_raw_set(TRACE[t], v, sizeof(v));
            bool r = strict(false);
            if (!r) printf("     %s with %s\n", PATTERN[p], TRACE[t]);
            bad += !r;
        }
    }
    CHECK(!bad, "with one single trace in the NVS (%d of them, one a sealed record): the page, nothing written", (int)(sizeof(TRACE) / sizeof(TRACE[0])));

    /* ks_new: a first start that a power cut ended; not with a record beside it */
    foreign_put(0);
    uint8_t one = 1;
    smp_storage_rec_raw_set(MAKING_KEY, &one, 1);
    bool again = restart() == SG_PROFILE_OPEN && both_same() && !kv(MAKING_KEY, false);
    foreign_put(0);
    smp_storage_rec_raw_set(MAKING_KEY, &one, 1);
    smp_storage_rec_raw_set("r0123456789abcd", s_pmk, 32);
    CHECK(again && strict(false), "the note of an interrupted first start alone: it is begun again; with a sealed record: the page");
    int cut = 0;
    bad = 0;
    for (; cut < 60; cut++) {
        foreign_put(0);
        s_ks_valid = false; s_ks_seq = 0; s_ks_sector = -1; s_ks_blank = s_ks_failed = s_nvs_failed = false;
        sg_profile_wipe();
        s_dead = false; s_ops = 0; s_cut = cut;
        sg_profile_boot();
        bool over = !s_dead;
        bad += restart() != SG_PROFILE_OPEN || !both_same() || kv(MAKING_KEY, false) != NULL;
        if (over) break;
    }
    CHECK(!bad && cut > 5 && cut < 60, "that first start, cut at each of %d steps: a new device after it", cut);

    /* a read that fails: not for this start */
    bad = 0;
    int before = 0, after = 0;          /* reads before it is decided, and those that check what was written */
    for (int i = 0; i < 400; i++) {
        foreign_put(0);
        s_read_bad = i;
        keep_state();
        sg_profile_boot_t b = restart_as(true);
        if (s_reads <= i) break;                /* it never came to this read */
        if (b == SG_PROFILE_OPEN) {
            after++;
            memcpy(s_mine, s_pmk, 32);
            bad += !opens(NULL);
            continue;
        }
        before++;
        bad += b != SG_PROFILE_UNREADABLE || !untouched() || after;
        bad += restart() != SG_PROFILE_OPEN;
    }
    CHECK(!bad && before >= 2 * KS_SECTOR / 256 && after > 0, "one of the %d reads before the decision fails: the page and nothing written, "
          "the next start is a new device; one of the %d after it: the store is written all the same", before, after);
    bad = 0;
    for (int s = 0; s < 2; s++) {
        foreign_put(0);
        s_bad_sector = s;
        bad += !strict(true);
        foreign_put(s == 0 ? 6 : 5);
        s_bad_sector = s;
        bad += !strict(true);
    }
    CHECK(!bad, "one sector does not answer: the page");
    foreign_put(0);
    s_nvs_down = true;
    bool down = strict(true);
    foreign_put(0);
    s_nvs_down = false;
    s_load_err = ESP_ERR_NO_MEM;
    bool mute = strict(true);
    foreign_put(0);
    restart();                          /* clean statics; it became a new device */
    foreign_put(0);
    keep_state();
    s_ks_valid = false; s_ks_seq = 0; s_ks_sector = -1;
    sg_profile_wipe();
    sg_profile_nvs_failed();
    CHECK(down && mute && sg_profile_boot() == SG_PROFILE_UNREADABLE && untouched(),
          "the NVS does not start, does not answer, or starts at the second try only: the page");

    /* an old profile whose two sectors are both damaged, the NVS empty: it
     * could be read again one day, so it is never written over */
    bad = 0;
    long n = 0;
    for (int lock = 0; lock < 3; lock++) {
        for (int kind = 0; kind < 2; kind++) {                  /* 0: of today, one sector */
            device(lock, kind == 0, 0);
            memset(s_nvs, 0, sizeof(s_nvs));
            for (size_t o = 0; o < sizeof(ks_frame_t) + (kind ? 72 : 0); o++) {
                size_t at = o < sizeof(ks_frame_t) ? o : KS_SIDE_OFF + o - sizeof(ks_frame_t);
                size_t other = sizeof(ks_frame_t) - 1 - o % sizeof(ks_frame_t);
                memcpy(s_flash, s_fl0, sizeof(s_flash));
                uint8_t keep[sizeof(s_flash)];
                memcpy(keep, s_flash, sizeof(keep));
                /* a side alone does not make a store unreadable */
                s_flash[at] ^= 0x40;
                s_flash[100] ^= at == 100 ? 0 : 1;
                if (kind) { s_flash[KS_SECTOR + at] ^= 0x10; s_flash[KS_SECTOR + other] ^= 0x81; }
                sg_profile_boot_t b = restart();
                n++;
                /* with the calculator noted beside the store it stands there */
                bad += b == SG_PROFILE_OPEN || s_open || kv(DEV_SECRET_KEY, false) != NULL;
                memcpy(s_fl0, keep, sizeof(keep));
            }
        }
    }
    CHECK(!bad, "an old profile, both sectors damaged at every byte and the NVS empty (%ld starts): never a new device", n);
    device(1, false, 0);
    static const uint8_t GONE[4][4] = { { 0, 0, 0, 0 }, { 0x12, 0x9d, 0xe4, 0xc8 }, { 0x57, 0x6f, 0xcb, 0x39 }, { 'S', 'G', 0, 0 } };
    bad = 0;
    for (int g = 0; g < 4; g++) {
        memcpy(s_flash, s_fl0, sizeof(s_flash));
        memset(s_nvs, 0, sizeof(s_nvs));
        for (int s = 0; s < 2; s++) {
            memcpy(s_flash + s * KS_SECTOR, GONE[g], 4);
            memcpy(s_flash + s * KS_SECTOR + KS_SIDE_OFF, GONE[g], 4);
        }
        uint8_t was[sizeof(s_flash)];
        memcpy(was, s_fl0, sizeof(was));
        bad += !strict(false);
        memcpy(s_fl0, was, sizeof(was));
    }
    CHECK(!bad, "only the marks gone, half gone or half erased: still ours, the page");
    /* the same with its NVS: whatever the sectors hold */
    bad = 0;
    for (int p = 0; p < PATTERNS; p++) {
        device(1, false, 0);
        uint8_t save[sizeof(s_nvs)];
        memcpy(save, s_nvs, sizeof(save));
        foreign_put(p);
        memcpy(s_nvs, save, sizeof(save));
        bad += !strict(false);
    }
    CHECK(!bad, "a device in use whose key partition holds other bytes: the page");
}
#endif

int main(int argc, char **argv)
{
    if (sodium_init() < 0) return 2;
    if (argc > 1 && !strcmp(argv[1], "-report")) {
        unreadable_all(true);
        return 0;
    }

    /* ---- the waits ---- */
    static const uint32_t want[] = { 0, 0, 0, 0, 0, 30, 60, 120, 240, 300, 300, 300 };
    bool w = true;
    for (int i = 0; i < 12; i++) w = w && sg_pin_wait_s(i) == want[i];
    CHECK(w && sg_pin_wait_s(250) == 300, "waits: none for four wrong PINs, then 30 s, 1, 2, 4 and always 5 minutes");

    /* ---- the first start ---- */
    memset(s_flash, 0xff, sizeof(s_flash));
    CHECK(sg_profile_boot() == SG_PROFILE_OPEN && sg_profile_lock_kind() == SG_LOCK_KIND_NONE, "first start: open, no lock");
    memcpy(s_mine, s_pmk, 32);
    CHECK(opens(NULL), "restart: open by itself");
    CHECK(sizeof(ks_t) == 384 && sizeof(ks_frame_t) == 420 && s_ks.version == 1, "the store keeps its size and its version");

    /* ---- what a PIN is ---- */
    CHECK(sg_profile_pin_candidate("1234") && sg_profile_pin_candidate("123456789012") && !sg_profile_pin_candidate("123") &&
              !sg_profile_pin_candidate("1234567890123") && !sg_profile_pin_candidate("12a4") &&
              !sg_profile_pin_candidate("") && !sg_profile_pin_candidate(NULL) && !sg_profile_pin_candidate("123+123"),
          "a PIN: 4 to 12 digits and nothing else");

    /* ---- the PIN ---- */
    CHECK(sg_profile_pin_set("482913") == 0 && sg_profile_lock_kind() == SG_LOCK_KIND_PIN && mine(), "PIN set, the profile stays open");
    CHECK(s_ks.flags == KS_FLAG_PIN, "the header says PIN");
    CHECK(sg_profile_check("482913") == 1 && sg_profile_check("482914") == 0, "the open profile knows its PIN");
    CHECK(restart() == SG_PROFILE_LOCKED && !s_open, "restart: locked");
    CHECK(sg_profile_unlock("000000") == 0 && !s_open && sg_profile_unlock("482913+1") == 0, "a wrong PIN and a calculation open nothing");
    CHECK(sg_profile_unlock("482913") == 1 && mine(), "the PIN opens it");
    int hit;
    uint8_t k[32], f;
    CHECK(try_all(SG_LOCK_KIND_PIN, "482913", &hit, k, &f, NULL) == 0 && hit >= 0 &&
              try_all(SG_LOCK_KIND_CALC, "482913", &hit, k, &f, NULL) == 0 && hit < 0,
          "the same digits under the calculator's name open nothing");

    /* ---- a reset in the middle of setting, changing, switching off ---- */
    static const struct { const char *was, *to, *what; } M[] = {
        { NULL, "482913", "set" }, { "482913", "77001", "changed" }, { "482913", NULL, "switched off" } };
    for (int m = 0; m < 3; m++) {
        int neither = 0, old = 0, neu = 0, cut = 0;
        for (cut = 0; cut < 40; cut++) {
            /* the start state */
            restart();
            if (!s_open) { s_now += 301000000; if (sg_profile_unlock("482913") != 1) sg_profile_unlock("77001"); }
            if (M[m].was) sg_profile_pin_set(M[m].was);
            else if (sg_profile_lock_kind() == SG_LOCK_KIND_PIN) sg_profile_pin_off();
            s_ops = 0;
            s_cut = cut;
            if (M[m].to) sg_profile_pin_set(M[m].to);
            else sg_profile_pin_off();
            bool over = !s_dead;
            uint8_t fl[sizeof(s_flash)];
            memcpy(fl, s_flash, sizeof(fl));
            bool o = opens(M[m].was);
            memcpy(s_flash, fl, sizeof(fl));
            bool n = opens(M[m].to);
            neither += !o && !n;
            old += o;
            neu += n;
            if (over) break;
        }
        CHECK(neither == 0 && old > 0 && neu > 0 && cut >= 3 && cut < 40,
              "power cut at each of %d steps while the PIN is %s: the old lock opened %d times, the new one %d, neither %d",
              cut, M[m].what, old, neu, neither);
    }

    /* ---- wrong PINs ---- */
    restart();
    if (!s_open) sg_profile_unlock("482913");
    CHECK(sg_profile_pin_set("482913") == 0 && restart() == SG_PROFILE_LOCKED && sg_profile_pin_wait_ms() == 0, "no wait at first");
    bool zero = true;
    for (int i = 0; i < 5; i++) zero = zero && sg_profile_unlock("1111") == 0;
    CHECK(zero && sg_profile_pin_wait_ms() == 30000, "five wrong: 30 s");
    CHECK(sg_profile_unlock("482913") == SG_PROFILE_WAIT && !s_open, "the right one is not checked meanwhile");
    s_now += 29000000;
    CHECK(sg_profile_pin_wait_ms() == 1000 && restart() == SG_PROFILE_LOCKED && sg_profile_pin_wait_ms() == 30000,
          "a restart: the count is kept, the wait starts again");
    s_now += 30000000;
    CHECK(sg_profile_unlock("1111") == 0 && sg_profile_pin_wait_ms() == 60000, "the sixth: 1 minute");
    s_now += 60000000;
    CHECK(sg_profile_unlock("482913") == 1 && restart() == SG_PROFILE_LOCKED && sg_profile_pin_wait_ms() == 0,
          "the right one: open, the count is 0 again");
    s_load_err = -1;
    s_pin_wrong = -1;
    CHECK(sg_profile_pin_wait_ms() > 0, "a count that cannot be read waits");
    s_load_err = 0;
    s_pin_wrong = -1;
    CHECK(sg_profile_pin_wait_ms() == 0 && sg_profile_unlock("482913") == 1, "and is read again later");
    CHECK(sg_profile_check("1111") == 0 && s_pin_wrong == 1 && sg_profile_check("482913") == 1 && s_pin_wrong == 0,
          "the same count for the present PIN in the settings");

    /* ---- the calculator ends the PIN, and the other way round ---- */
    CHECK(sg_profile_calc_classify("123+123") == 0 && sg_profile_calc_set("123+123") == 0 &&
              sg_profile_lock_kind() == SG_LOCK_KIND_CALC && s_ks.flags == KS_FLAG_CALC, "Incognito activated: the PIN ends");
    CHECK(sg_profile_pin_set("482913") == -1 && sg_profile_pin_off() == -1, "no PIN beside the calculator");
    CHECK(opens("123+123"), "the calculation opens it");
    restart();
    CHECK(sg_profile_unlock("482913") == 0 && sg_profile_unlock("123123") == 0 && !s_open && s_pin_wrong <= 0,
          "the old PIN opens nothing in the calculator, nothing is counted");

    /* ---- a store of older firmware: the same bytes ---- */
    uint8_t x[32], in[15 + 32 + 16], kek[32];
    int e = -1;
    CHECK(crypto_pwhash(x, 32, "123+123", 7, s_ks.common_salt, 1, (size_t)9216 * 1024, crypto_pwhash_ALG_ARGON2ID13) == 0, "Argon2id");
    for (int i = 0; i < 4; i++) {
        memcpy(in, "simplego-kek-v1", 15);
        memcpy(in + 15, x, 32);
        memcpy(in + 47, s_ks.e[i].salt, 16);
        crypto_auth_hmacsha256(kek, in, sizeof(in), kv(DEV_SECRET_KEY, false)->v);
        if (entry_open(&s_ks.e[i], i, kek, k, &f) == 0) e = i;
    }
    CHECK(e >= 0 && memcmp(k, s_mine, 32) == 0, "a calculation's entry is what Phone 15 wrote");

    /* ---- the emergency profile outlives a PIN ---- */
    sg_profile_unlock("123+123");
    CHECK(!sg_profile_is_new() && sg_profile_emergency_set("55+66", false) == 0, "emergency calculation set");
    CHECK(sg_profile_calc_off(false) == 0 && opens(NULL) && sg_profile_pin_set("482913") == 0 && opens("482913"),
          "the calculator off, its profile kept, a PIN set");
    CHECK(sg_profile_calc_set("123+123") == 0 && restart() == SG_PROFILE_LOCKED && sg_profile_unlock("55+66") == 1 && !mine(),
          "the calculator again: the emergency calculation opens the second profile");
    CHECK(sg_profile_is_new(), "which has not been used");
    sg_profile_new_done();
    CHECK(!sg_profile_is_new() && opens("123+123"), "and is, from then on; the first profile is there");

    unreadable_all(false);
#ifndef OLD_CODE
    two_copies();
    foreign();
#endif

    printf("%d ok, %d failed\n%s\n", s_ok, s_failed, s_failed ? "FAIL" : "PASS");
    return s_failed != 0;
}
