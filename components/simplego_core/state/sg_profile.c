/**
 * SimpleGo - sg_profile.c
 * Profiles, the profile master key, the key store and the calculator lock
 * (sg_profile.h, docs/security/profiles-and-keys.md).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "sg_profile.h"
#include "sg_cardfile.h"
#include "sg_filewait.h"
#include "sg_files.h"
#include "sg_profile_keys.h"
#include "sg_app_store.h"
#include "sg_app_store_int.h"
#include "sg_rec_form.h"
#include "sg_pin_wait.h"
#include "nvs.h"
#include "smp_storage.h"
#include "sg_transport_mode.h"
#include "sg_crypto.h"
#include "sg_entropy.h"
#include "core_platform.h"

#include <stddef.h>
#include <string.h>
#include <strings.h>
#include <stdio.h>
#include <dirent.h>
#include <sys/stat.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_partition.h"
#include "esp_heap_caps.h"
#include "sodium.h"
#include "esp_memory_utils.h"
#include "sg_mem.h"
#include <stdlib.h>

static const char *TAG = "SG_PROFILE";

/* ============================================================
 * Format
 * ============================================================ */

#define KS_MAGIC        "SGK1"
#define KS_VERSION      1
#define KS_ENTRIES      4
#define KS_FLAG_CALC    0x01
#define KS_FLAG_PIN     0x02            /* Phone 37: the host's PIN (never with CALC) */
#define KS_FLAGS_LOCK   (KS_FLAG_CALC | KS_FLAG_PIN)

/* Argon2id cost (docs, section 12): one pass over 9 MiB, about 0.51 s on
 * the P4 (the time grows with passes x memory; memory is what makes a
 * guess expensive on other hardware, so one pass and more memory). Fixed in
 * the key store header when it is created: a key store keeps its values */
#define KS_OPSLIMIT     1
#define KS_MEMLIMIT_KIB (SG_PROFILE_ARGON2_BYTES / 1024)

/* Argon2id without memory: the shared block is cleared and it runs again,
 * this many times in all */
#define X_ATTEMPTS      3
#define X_RECLAIM_MS    3000

#define ENT_SALT        16
#define ENT_NONCE       crypto_aead_xchacha20poly1305_ietf_NPUBBYTES   /* 24 */
#define ENT_PT          33                                             /* PMK + flags */
#define ENT_CT          (ENT_PT + crypto_aead_xchacha20poly1305_ietf_ABYTES)

#define EF_ERASE_OTHER  0x01    /* opening it destroys the other slot */
#define EF_SECONDARY    0x02    /* made as an emergency profile (docs 8.4) */

typedef struct __attribute__((packed)) {
    uint8_t salt[ENT_SALT];
    uint8_t nonce[ENT_NONCE];
    uint8_t sealed[ENT_CT];
} ks_entry_t;

typedef struct __attribute__((packed)) {
    char magic[4];
    uint8_t version;
    uint8_t flags;
    uint8_t opslimit;
    uint8_t reserved;
    uint32_t memlimit_kib;
    uint8_t common_salt[16];
    ks_entry_t e[KS_ENTRIES];
} ks_t;

/* in flash: the store, a sequence number, SHA-256 over both */
typedef struct __attribute__((packed)) {
    ks_t ks;
    uint32_t seq;
    uint8_t sha[32];
} ks_frame_t;

/* Phone 38: beside the store in each sector, where an older firmware does not
 * look: the second copy of the device secret and the kind of the lock (which
 * the store's header says in the clear, too) */
typedef struct __attribute__((packed)) {
    char magic[4];
    uint8_t version;
    uint8_t kind;           /* sg_lock_kind_t */
    uint8_t has_secret;
    uint8_t reserved;
    uint8_t secret[32];
    uint8_t sha[32];
} ks_side_t;

_Static_assert(sizeof(ks_entry_t) == 89, "key entry size");
_Static_assert(sizeof(ks_t) == 384, "key store size");
_Static_assert(sizeof(ks_side_t) == 72, "key store side size");

#define KS_PART_LABEL   "sg_keys"
#define KS_SECTOR       4096
#define KS_SIDE_OFF     1024
#define KS_SIDE_MAGIC   "SGS1"
#define KS_NVS_KEY      "ks"
#define KS_NVS_KEY2     "ks2"
#define DEV_SECRET_KEY  "dev_s"
#define DEV_SECRET_KEY2 "dev_s2"    /* where the sectors do not hold the second copy */
#define KIND_KEY        "lock_k"    /* the kind of the lock once more (device key, u8) */
#define MAKING_KEY      "ks_new"    /* the first key store is being made (device key, u8) */
#define READ_TRIES      3           /* before something counts as not readable */

/* The device secret is plain in NVS, so a plain copy in the key partition
 * tells nothing new. With an encrypted NVS it would: there the second copy
 * is a second record. */
#if CONFIG_NVS_ENCRYPTION
#define SIDE_SECRET     0
#else
#define SIDE_SECRET     1
#endif
#define PIN_WRONG_KEY   "pin_n"     /* wrong PINs in a row (device key, u8) */
#define EMG_REC         "emg"       /* the profile's emergency calculation */
#define CLEANUP_REC     "cln"       /* an erase whose cleanup has not ended */
#define PAD_REC         "pad"       /* every record has the form of sg_rec_form.h */
#define NEW_REC         "new"       /* a profile made by an emergency calculation, not used yet */

typedef struct __attribute__((packed)) {
    uint8_t version;
    uint8_t entry;          /* the entry the emergency calculation opens */
    uint8_t erase;          /* mode: 1 erase, 0 keep closed */
    uint8_t reserved;
    uint8_t kek[32];        /* its KEK: the mode can change without it */
} emg_rec_t;

/* ============================================================
 * State
 * ============================================================ */

static ks_t s_ks;
static bool s_ks_valid;
static uint32_t s_ks_seq;
static int s_ks_sector = -1;           /* partition sector of the valid copy */
static bool s_ks_blank;                /* both places were read and hold nothing at all */
static bool s_ks_failed;               /* a read of the partition failed in this start */
static bool s_nvs_failed;              /* the NVS did not start at the first try */
static const esp_partition_t *s_part;

static bool s_open;
static int s_entry = -1;               /* the entry the profile was opened from */
static uint8_t s_entry_flags;
static uint8_t s_pmk[32];
static uint8_t s_kname[32], s_krec[32], s_kfile[32], s_kstore[32];

static uint8_t s_dsec[32];
static bool s_dsec_ok;
static bool s_dsec_other;              /* the NVS holds another one than the key partition */

static int64_t s_last_check_us;

/* wrong PINs in a row, and since when the next one waits */
static int s_pin_wrong = -1;            /* -1: not read yet */
static int64_t s_pin_wait_from;
static volatile bool s_cleanup_pending;
/* Phone 15b: a lock without a restart stops the cleanup between two
 * files or records; the next unlock starts it again (CLEANUP_REC) */
static volatile bool s_cleanup_stop;
static volatile bool s_cleanup_running;
static bool s_cleanup_started;          /* a cleanup task was created in this run */

/* ============================================================
 * Small helpers
 * ============================================================ */

static int hmac(const uint8_t key[32], const uint8_t *in, size_t len, uint8_t out[32])
{
    return crypto_auth_hmacsha256(out, in, len, key);
}

static int hkdf(const uint8_t ikm[32], const char *info, uint8_t out[32])
{
    return sg_hkdf_sha256(NULL, 0, ikm, 32, (const uint8_t *)info, strlen(info), out, 32);
}

static int rnd(void *buf, size_t len)
{
    return sg_entropy_fill(buf, len) == SG_ENTROPY_OK ? 0 : -1;
}

static void hex(const uint8_t *in, size_t n, char *out)
{
    static const char d[] = "0123456789abcdef";
    for (size_t i = 0; i < n; i++) {
        out[2 * i] = d[in[i] >> 4];
        out[2 * i + 1] = d[in[i] & 15];
    }
    out[2 * n] = '\0';
}

static int slot_of(int entry) { return entry / 2; }
static int primary_of_slot(int slot) { return slot * 2; }

/* ============================================================
 * Two places for the key store and the device secret (docs, section 6)
 *
 * Phone 38: what cannot be read is not empty. Both places hold the same,
 * present store; a place that does not answer is neither written nor
 * erased, and a device counts as new only when every trace says so.
 * ============================================================ */

typedef enum {
    PLACE_BLANK,        /* read, nothing was ever written there */
    PLACE_GOOD,
    PLACE_BAD,          /* read, and it is no key store */
    PLACE_ERR,          /* it does not answer */
} place_t;

static const char *const NVS_PLACE[2] = { KS_NVS_KEY, KS_NVS_KEY2 };

static void frame_sha(const ks_frame_t *f, uint8_t out[32])
{
    sg_sha256((const uint8_t *)f, offsetof(ks_frame_t, sha), out);
}

static bool frame_ok(const ks_frame_t *f)
{
    uint8_t sha[32];
    frame_sha(f, sha);
    return memcmp(f->ks.magic, KS_MAGIC, 4) == 0 && f->ks.version == KS_VERSION &&
           sodium_memcmp(sha, f->sha, 32) == 0;
}

static bool side_ok(const ks_side_t *x)
{
    uint8_t sha[32];
    sg_sha256((const uint8_t *)x, offsetof(ks_side_t, sha), sha);
    return memcmp(x->magic, KS_SIDE_MAGIC, 4) == 0 && x->version == 1 && sodium_memcmp(sha, x->sha, 32) == 0;
}

static sg_lock_kind_t kind_of(uint8_t flags)
{
    return flags & KS_FLAG_CALC ? SG_LOCK_KIND_CALC : flags & KS_FLAG_PIN ? SG_LOCK_KIND_PIN : SG_LOCK_KIND_NONE;
}

static bool all_ff(const uint8_t *b, size_t n)
{
    for (size_t i = 0; i < n; i++) if (b[i] != 0xff) return false;
    return true;
}

static esp_err_t part_read(size_t off, void *b, size_t n)
{
    esp_err_t e = esp_partition_read(s_part, off, b, n);
    if (e != ESP_OK) s_ks_failed = true;
    return e;
}

static place_t sector_blank(int i)
{
    uint8_t b[256];
    for (size_t o = 0; o < KS_SECTOR; o += sizeof(b)) {
        if (part_read((size_t)i * KS_SECTOR + o, b, sizeof(b)) != ESP_OK) return PLACE_ERR;
        if (!all_ff(b, sizeof(b))) return PLACE_BAD;
    }
    return PLACE_BLANK;
}

static place_t place_read(int i, ks_frame_t *f)
{
    place_t st = PLACE_ERR;
    for (int t = 0; t < READ_TRIES && st != PLACE_GOOD; t++) {
        if (s_part) {
            if (part_read((size_t)i * KS_SECTOR, f, sizeof(*f)) != ESP_OK) st = PLACE_ERR;
            else st = frame_ok(f) ? PLACE_GOOD : PLACE_BAD;
            continue;
        }
        size_t len = 0;
        esp_err_t e = smp_storage_load_blob(NVS_PLACE[i], f, sizeof(*f), &len);
        if (e == ESP_ERR_NVS_NOT_FOUND) return PLACE_BLANK;
        st = e != ESP_OK ? PLACE_ERR : len == sizeof(*f) && frame_ok(f) ? PLACE_GOOD : PLACE_BAD;
    }
    return st == PLACE_BAD && s_part && all_ff((const uint8_t *)f, sizeof(*f)) ? sector_blank(i) : st;
}

static place_t side_read(int i, ks_side_t *x)
{
    if (!s_part) return PLACE_BLANK;
    place_t st = PLACE_ERR;
    for (int t = 0; t < READ_TRIES && st != PLACE_GOOD; t++) {
        if (part_read((size_t)i * KS_SECTOR + KS_SIDE_OFF, x, sizeof(*x)) != ESP_OK) st = PLACE_ERR;
        else st = side_ok(x) ? PLACE_GOOD : all_ff((const uint8_t *)x, sizeof(*x)) ? PLACE_BLANK : PLACE_BAD;
    }
    return st;
}

static bool ks_read(void)
{
    ks_frame_t f;
    s_part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, KS_PART_LABEL);
    s_ks_blank = true;
    s_ks_valid = false;
    for (int i = 0; i < 2; i++) {
        place_t st = place_read(i, &f);
        if (st != PLACE_BLANK) s_ks_blank = false;
        if (st != PLACE_GOOD || (s_ks_valid && f.seq <= s_ks_seq)) continue;
        s_ks = f.ks;
        s_ks_seq = f.seq;
        s_ks_sector = i;
        s_ks_valid = true;
    }
    return s_ks_valid;
}

/* The frame and what stands beside it into place i, and read back. A place
 * that was begun and does not hold them is left without a store. */
static int place_write(int i, const ks_frame_t *f, const ks_side_t *x)
{
    if (!s_part) return smp_storage_save_blob_sync(NVS_PLACE[i], f, sizeof(*f)) == ESP_OK ? 0 : -1;
    const size_t at = (size_t)i * KS_SECTOR;
    for (int t = 0; t < READ_TRIES; t++) {
        ks_frame_t bf;
        ks_side_t bx;
        bool ok = esp_partition_erase_range(s_part, at, KS_SECTOR) == ESP_OK &&
                  esp_partition_write(s_part, at + KS_SIDE_OFF, x, sizeof(*x)) == ESP_OK &&
                  esp_partition_write(s_part, at, f, sizeof(*f)) == ESP_OK &&
                  esp_partition_read(s_part, at, &bf, sizeof(bf)) == ESP_OK &&
                  esp_partition_read(s_part, at + KS_SIDE_OFF, &bx, sizeof(bx)) == ESP_OK &&
                  memcmp(&bf, f, sizeof(bf)) == 0 && memcmp(&bx, x, sizeof(bx)) == 0;
        sodium_memzero(&bx, sizeof(bx));
        if (ok) return 0;
    }
    esp_partition_erase_range(s_part, at, KS_SECTOR);
    return -1;
}

static void frame_make(const ks_t *ks, uint32_t seq, ks_frame_t *f, ks_side_t *x)
{
    f->ks = *ks;
    f->seq = seq;
    frame_sha(f, f->sha);
    memset(x, 0, sizeof(*x));
    memcpy(x->magic, KS_SIDE_MAGIC, 4);
    x->version = 1;
    x->kind = (uint8_t)kind_of(ks->flags);
    x->has_secret = SIDE_SECRET;
    if (SIDE_SECRET) memcpy(x->secret, s_dsec, sizeof(x->secret));
    sg_sha256((const uint8_t *)x, offsetof(ks_side_t, sha), x->sha);
}

/* the kind of the lock beside the key store: for a start that cannot read it */
static void kind_note(void)
{
    uint8_t k = (uint8_t)kind_of(s_ks.flags), was = 0xff;
    size_t len = 0;
    if (smp_storage_load_blob(KIND_KEY, &was, 1, &len) == ESP_OK && len == 1 && was == k) return;
    smp_storage_save_blob_sync(KIND_KEY, &k, 1);
}

/* ============================================================
 * Device secret (docs, section 4)
 * ============================================================ */

/* The second copy: 1 there, 0 there is none, -1 not readable */
static int dsec_second(uint8_t out[32])
{
    ks_side_t x;
    bool unknown = false;
    if (SIDE_SECRET && s_part) {
        for (int k = 0; k < 2; k++) {
            int i = s_ks_sector == 1 ? 1 - k : k;       /* the one beside the store first */
            place_t st = side_read(i, &x);
            bool here = st == PLACE_GOOD && x.has_secret;
            if (here) memcpy(out, x.secret, 32);
            sodium_memzero(&x, sizeof(x));
            if (here) return 1;
            if (st == PLACE_BAD || st == PLACE_ERR) unknown = true;
        }
        return unknown ? -1 : 0;
    }
    size_t len = 0;
    esp_err_t e = smp_storage_load_blob(DEV_SECRET_KEY2, out, 32, &len);
    return e == ESP_OK && len == 32 ? 1 : e == ESP_ERR_NVS_NOT_FOUND ? 0 : -1;
}

/* Fills s_dsec: 1 found, 0 there has never been one, -1 not readable.
 * Never makes one: that is ks_create's. */
static int dsec_find(void)
{
    if (s_dsec_ok) return 1;
    uint8_t first[32];
    size_t len = 0;
    esp_err_t e = smp_storage_load_blob(DEV_SECRET_KEY, first, sizeof(first), &len);
    bool have = e == ESP_OK && len == sizeof(first);
    int second = dsec_second(s_dsec);
    /* the copy beside the store belongs to it; the NVS may have been made
     * anew by an older firmware */
    if (second == 1) s_dsec_other = have && sodium_memcmp(first, s_dsec, sizeof(first)) != 0;
    else if (have) memcpy(s_dsec, first, sizeof(first));
    sodium_memzero(first, sizeof(first));
    s_dsec_ok = have || second == 1;
    return s_dsec_ok ? 1 : e == ESP_ERR_NVS_NOT_FOUND && second == 0 ? 0 : -1;
}

int sg_device_secret(const uint8_t *in, size_t len, uint8_t out[32])
{
    if (dsec_find() != 1) return -1;
    return hmac(s_dsec, in, len, out);
}

/* ============================================================
 * Key store in flash
 * ============================================================ */

/* Write the new store: whole into the place that is not in use, then into
 * the other one, whose old store is erased by that. So a replaced entry is
 * physically gone, and a power cut leaves one valid store: the next start
 * brings the other place up to it (copies_settle). */
static int ks_write(const ks_t *ks)
{
    if (dsec_find() != 1) return -1;
    ks_frame_t f;
    ks_side_t x;
    frame_make(ks, s_ks_seq + 1, &f, &x);
    int target = s_ks_sector == 0 ? 1 : 0;
    if (place_write(target, &f, &x) != 0) {
        sodium_memzero(&x, sizeof(x));
        ESP_LOGE(TAG, "key store: write failed");
        return -1;
    }
    s_ks = *ks;
    s_ks_seq = f.seq;
    s_ks_sector = target;
    s_ks_valid = true;
    if (place_write(1 - target, &f, &x) != 0) ESP_LOGE(TAG, "key store: only one copy for now");
    sodium_memzero(&x, sizeof(x));
    kind_note();
    return 0;
}

/* The second copies: made at the first start with a firmware that has them,
 * and again whenever one is damaged or a power cut left an old one. A place
 * that does not answer stays as it is. proven: a profile was opened with
 * what was read, so another device secret in the NVS is the wrong one. */
static void copies_settle(bool proven)
{
    /* from now on there are traces of this firmware: the transport mode has
     * to be written down before (sg_transport_mode.h) */
    if (!s_ks_valid || !s_dsec_ok || !sg_transport_mode_settle()) return;
    ks_frame_t f, was;
    ks_side_t x, wx;
    frame_make(&s_ks, s_ks_seq, &f, &x);
    bool both = true;
    for (int k = 0; k < 2 && both; k++) {
        int i = k == 0 ? 1 - s_ks_sector : s_ks_sector;     /* the one in use only when the other is good */
        place_t st = place_read(i, &was), sx = side_read(i, &wx);
        bool same = st == PLACE_GOOD && memcmp(&was, &f, sizeof(f)) == 0 &&
                    (!s_part || (sx == PLACE_GOOD && memcmp(&wx, &x, sizeof(x)) == 0));
        if (same) continue;
        if (st == PLACE_ERR || sx == PLACE_ERR) both = false;
        else if (place_write(i, &f, &x) != 0) both = false;
        else ESP_LOGW(TAG, "key store: copy %d written again", k);     // log-ok: 0 or 1, no key
    }
    sodium_memzero(&x, sizeof(x));
    sodium_memzero(&wx, sizeof(wx));
    kind_note();
    uint8_t d[32];
    size_t len = 0;
    esp_err_t e = smp_storage_load_blob(DEV_SECRET_KEY, d, sizeof(d), &len);
    bool good = e == ESP_OK && len == sizeof(d) && sodium_memcmp(d, s_dsec, sizeof(d)) == 0;
    if (!good && (proven || e == ESP_ERR_NVS_NOT_FOUND) &&
        smp_storage_save_blob_sync(DEV_SECRET_KEY, s_dsec, sizeof(s_dsec)) == ESP_OK) {
        s_dsec_other = false;
        ESP_LOGW(TAG, "device secret: its first copy written again");
    }
    if (!SIDE_SECRET || !s_part) {
        e = smp_storage_load_blob(DEV_SECRET_KEY2, d, sizeof(d), &len);
        good = e == ESP_OK && len == sizeof(d) && sodium_memcmp(d, s_dsec, sizeof(d)) == 0;
        if (!good && (proven || e == ESP_ERR_NVS_NOT_FOUND)) smp_storage_save_blob_sync(DEV_SECRET_KEY2, s_dsec, sizeof(s_dsec));
    }
    sodium_memzero(d, sizeof(d));
    if (smp_storage_exists(MAKING_KEY)) smp_storage_delete(MAKING_KEY);
}

bool sg_profile_has_copies(void)
{
    if (!s_part) s_part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, KS_PART_LABEL);
    if (!s_part) return smp_storage_exists(DEV_SECRET_KEY2);
    ks_side_t x;
    bool there = false;
    for (int i = 0; i < 2 && !there; i++) {
        place_t st = side_read(i, &x);
        there = st == PLACE_GOOD || st == PLACE_ERR;
        sodium_memzero(&x, sizeof(x));
    }
    return there;
}

/* The first key store was begun and not finished: nothing can have been
 * stored in a profile yet */
static bool making(void)
{
    uint8_t v = 0;
    size_t len = 0;
    return smp_storage_load_blob(MAKING_KEY, &v, 1, &len) == ESP_OK && len == 1 && v == 1;
}

/* Our mark at the beginning of a store or of what stands beside it, also a
 * damaged one: two of its four bytes, or three quarters of its bits, or a
 * half erased one (an erase only sets bits). About one in seventy boards with
 * random other bytes looks like that, too: it is then erased by hand. */
static bool mark_left(const char m[4], const char *mark)
{
    int same = 0, wrong = 0;
    bool ones = true, ff = true;
    for (int i = 0; i < 4; i++) {
        uint8_t b = (uint8_t)m[i], k = (uint8_t)mark[i];
        same += b == k;
        for (uint8_t d = b ^ k; d; d &= (uint8_t)(d - 1)) wrong++;
        ones = ones && (b & k) == k;
        ff = ff && b == 0xff;
    }
    return !ff && (same >= 2 || wrong <= 8 || ones);
}

/* What lies in the two sectors was never ours: both were read whole and
 * without an error, and neither carries a mark of ours. A store whose mark
 * alone is gone is told by its checksum. (Another firmware was on the board:
 * the partition lies where that one had something else.) */
static bool sectors_foreign(void)
{
    if (!s_part) return false;
    for (int i = 0; i < 2; i++) {
        const size_t at = (size_t)i * KS_SECTOR;
        uint8_t b[256];
        for (size_t o = 0; o < KS_SECTOR; o += sizeof(b)) part_read(at + o, b, sizeof(b));
        ks_frame_t f;
        ks_side_t x;
        if (part_read(at, &f, sizeof(f)) != ESP_OK || part_read(at + KS_SIDE_OFF, &x, sizeof(x)) != ESP_OK) return false;
        bool ours = mark_left(f.ks.magic, KS_MAGIC) || mark_left(x.magic, KS_SIDE_MAGIC);
        memcpy(f.ks.magic, KS_MAGIC, 4);
        f.ks.version = KS_VERSION;
        memcpy(x.magic, KS_SIDE_MAGIC, 4);
        x.version = 1;
        ours = ours || frame_ok(&f) || side_ok(&x);
        sodium_memzero(&x, sizeof(x));
        if (ours) return false;
    }
    return !s_ks_failed;
}

/* Every trace says that nobody ever used this device: no key store in
 * either place, no device secret, no record of a profile. Bytes of another
 * firmware count as no key store only when the NVS came up and holds nothing
 * of ours at all, not even a device key. Nothing is erased for it here:
 * the first key store is written over them (ks_create). */
void sg_profile_nvs_failed(void) { s_nvs_failed = true; }

static bool device_is_new(void)
{
    if (smp_storage_rec_count() != 0) return false;
    if (making()) return true;
    if (s_ks_blank) return dsec_find() == 0;
    return !s_nvs_failed && smp_storage_dev_count() == 0 && sectors_foreign();
}

/* The store cannot be read: was the calculator the lock? Whatever says so
 * is believed: then the calculator stands there. */
static sg_lock_kind_t kind_left(void)
{
    uint8_t k = 0;
    size_t len = 0;
    if (smp_storage_load_blob(KIND_KEY, &k, 1, &len) == ESP_OK && len == 1 && k == SG_LOCK_KIND_CALC) return SG_LOCK_KIND_CALC;
    for (int i = 0; i < 2 && s_part; i++) {
        ks_side_t x;
        ks_frame_t f;
        bool calc = side_read(i, &x) == PLACE_GOOD && x.kind == SG_LOCK_KIND_CALC;
        sodium_memzero(&x, sizeof(x));
        if (place_read(i, &f) == PLACE_BAD && memcmp(f.ks.magic, KS_MAGIC, 4) == 0 && f.ks.version == KS_VERSION &&
            (f.ks.flags & KS_FLAGS_LOCK) == KS_FLAG_CALC) calc = true;
        if (calc) return SG_LOCK_KIND_CALC;
    }
    return SG_LOCK_KIND_UNREADABLE;
}

sg_lock_kind_t sg_profile_lock_kind(void)
{
    if (!s_ks_valid) {
        /* the partition needs no NVS: this works before nvs_flash_init. What
         * says more about a store that cannot be read is in the NVS. */
        if (!esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, KS_PART_LABEL)) {
            smp_storage_init();
        }
        if (!ks_read()) {
            smp_storage_init();
            return device_is_new() ? SG_LOCK_KIND_NONE : kind_left();
        }
    }
    return kind_of(s_ks.flags);
}

bool sg_profile_calc_enabled(void)
{
    return sg_profile_lock_kind() == SG_LOCK_KIND_CALC;
}

/* ============================================================
 * Entries
 * ============================================================ */

static void entry_ad(int idx, uint8_t ad[5])
{
    memcpy(ad, KS_MAGIC, 4);
    ad[4] = (uint8_t)idx;
}

static int entry_random(ks_entry_t *e)
{
    return rnd(e, sizeof(*e));
}

/* X = Argon2id(calc, common salt): once per calculation. Its parameters
 * are fixed, so it fails only for want of memory: that is never a wrong
 * calculation. The shared block is cleared (its holder hands it back) and
 * it runs again; SG_PROFILE_NOMEM if it still gets none. */
static int derive_x(const char *calc, uint8_t x[32])
{
    for (int i = 1;; i++) {
        if (crypto_pwhash(x, 32, calc, strlen(calc), s_ks.common_salt,
                          s_ks.opslimit, (size_t)s_ks.memlimit_kib * 1024,
                          crypto_pwhash_ALG_ARGON2ID13) == 0) {
            if (i > 1) ESP_LOGW(TAG, "Argon2id ran at attempt %d", i);
            return 0;
        }
        sodium_memzero(x, 32);
        ESP_LOGE(TAG, "MEMORY FAULT: Argon2id got no %u KB (attempt %d of %d; the calculation was "
                 "not checked, this is not a wrong calculation); PSRAM largest free block %u KB, "
                 "the shared block held by: %s", (unsigned)s_ks.memlimit_kib, i, X_ATTEMPTS,
                 (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) / 1024),
                 sg_mem_arena_user_name(sg_mem_arena_holder()));
        if (i == X_ATTEMPTS) return SG_PROFILE_NOMEM;
        bool clear = sg_mem_arena_reclaim(SG_ARENA_ARGON2, X_RECLAIM_MS);
        ESP_LOGW(TAG, "shared block %s", clear ? "cleared" : "still held");
    }
}

/* The key of an entry from what was typed. The PIN has a name of its own:
 * the same digits give another key there than in the calculator. */
static int kek_typed(sg_lock_kind_t kind, const uint8_t x[32], const uint8_t salt[ENT_SALT], uint8_t kek[32])
{
    static const char calc[] = "simplego-kek-v1", pin[] = "simplego-pin-v1";
    _Static_assert(sizeof(calc) == sizeof(pin), "key names of one length");
    uint8_t in[sizeof(calc) - 1 + 32 + ENT_SALT];
    memcpy(in, kind == SG_LOCK_KIND_PIN ? pin : calc, sizeof(calc) - 1);
    memcpy(in + sizeof(calc) - 1, x, 32);
    memcpy(in + sizeof(calc) - 1 + 32, salt, ENT_SALT);
    int rc = sg_device_secret(in, sizeof(in), kek);
    sodium_memzero(in, sizeof(in));
    return rc;
}

static int kek_nocalc(const uint8_t salt[ENT_SALT], uint8_t kek[32])
{
    static const char label[] = "simplego-nocalc-v1";
    uint8_t in[sizeof(label) - 1 + ENT_SALT];
    memcpy(in, label, sizeof(label) - 1);
    memcpy(in + sizeof(label) - 1, salt, ENT_SALT);
    return sg_device_secret(in, sizeof(in), kek);
}

/* Seal pmk and flags into e (its salt stays) under kek */
static int entry_seal(ks_entry_t *e, int idx, const uint8_t kek[32], const uint8_t pmk[32], uint8_t flags)
{
    uint8_t pt[ENT_PT], ad[5];
    memcpy(pt, pmk, 32);
    pt[32] = flags;
    entry_ad(idx, ad);
    int rc = rnd(e->nonce, sizeof(e->nonce));
    if (rc == 0) {
        rc = crypto_aead_xchacha20poly1305_ietf_encrypt(e->sealed, NULL, pt, sizeof(pt), ad, sizeof(ad),
                                                        NULL, e->nonce, kek);
    }
    sodium_memzero(pt, sizeof(pt));
    return rc;
}

static int entry_open(const ks_entry_t *e, int idx, const uint8_t kek[32], uint8_t pmk[32], uint8_t *flags)
{
    uint8_t pt[ENT_PT], ad[5];
    entry_ad(idx, ad);
    int rc = crypto_aead_xchacha20poly1305_ietf_decrypt(pt, NULL, NULL, e->sealed, sizeof(e->sealed),
                                                        ad, sizeof(ad), e->nonce, kek);
    if (rc == 0) {
        memcpy(pmk, pt, 32);
        *flags = pt[32];
    }
    sodium_memzero(pt, sizeof(pt));
    return rc;
}

/* All four entries under calc (a calculation or a PIN), always all four in the same order. Fills
 * the index, PMK, flags and KEK of the first entry that opens (-1 if
 * none). Returns 0, or the derivation's error (SG_PROFILE_NOMEM: no
 * memory). */
static int try_all(sg_lock_kind_t kind, const char *calc, int *hit, uint8_t pmk[32], uint8_t *flags, uint8_t kek_out[32])
{
    uint8_t x[32], kek[32], p[32], f = 0;
    *hit = -1;
    int64_t t0 = esp_timer_get_time();
    int rc = derive_x(calc, x);
    if (rc != 0) return rc;
    for (int i = 0; i < KS_ENTRIES; i++) {
        int ok = kek_typed(kind, x, s_ks.e[i].salt, kek) == 0 && entry_open(&s_ks.e[i], i, kek, p, &f) == 0;
        if (ok && *hit < 0) {
            *hit = i;
            memcpy(pmk, p, 32);
            *flags = f;
            if (kek_out) memcpy(kek_out, kek, 32);
        }
    }
    s_last_check_us = esp_timer_get_time() - t0;
    sodium_memzero(x, sizeof(x));
    sodium_memzero(kek, sizeof(kek));
    sodium_memzero(p, sizeof(p));
    return 0;
}

/* A new salt for entry idx, its KEK from calc (a calculation or a PIN;
 * kind NONE: device only), sealed */
static int entry_new(ks_t *ks, int idx, sg_lock_kind_t kind, const char *calc, const uint8_t pmk[32], uint8_t flags,
                     uint8_t kek_out[32])
{
    ks_entry_t *e = &ks->e[idx];
    uint8_t kek[32];
    int rc = rnd(e->salt, sizeof(e->salt));
    if (rc == 0) {
        if (kind != SG_LOCK_KIND_NONE) {
            uint8_t x[32];
            rc = derive_x(calc, x);
            if (rc == 0) rc = kek_typed(kind, x, e->salt, kek);
            sodium_memzero(x, sizeof(x));
        } else {
            rc = kek_nocalc(e->salt, kek);
        }
    }
    if (rc == 0) rc = entry_seal(e, idx, kek, pmk, flags);
    if (rc == 0 && kek_out) memcpy(kek_out, kek, 32);
    sodium_memzero(kek, sizeof(kek));
    return rc;
}

/* ============================================================
 * The open profile
 * ============================================================ */

static int profile_open(const uint8_t pmk[32], int entry, uint8_t flags)
{
    memcpy(s_pmk, pmk, 32);
    if (hkdf(s_pmk, "simplego-profile-name-v1", s_kname) != 0 ||
        hkdf(s_pmk, "simplego-profile-record-v1", s_krec) != 0 ||
        hkdf(s_pmk, "simplego-profile-file-v1", s_kfile) != 0 ||
        hkdf(s_pmk, "simplego-profile-store-v1", s_kstore) != 0) {
        sg_profile_wipe();
        return -1;
    }
    s_entry = entry;
    s_entry_flags = flags;
    s_open = true;
    sg_profile_test_keep();
    ESP_LOGI(TAG, "profile open");   // log-ok: no slot, no entry, no key
    return 0;
}

bool sg_profile_is_open(void)
{
    return s_open;
}

void sg_profile_wipe(void)
{
    s_open = false;
    sodium_memzero(s_pmk, sizeof(s_pmk));
    sodium_memzero(s_kname, sizeof(s_kname));
    sodium_memzero(s_krec, sizeof(s_krec));
    sodium_memzero(s_kfile, sizeof(s_kfile));
    sodium_memzero(s_kstore, sizeof(s_kstore));
    sodium_memzero(s_dsec, sizeof(s_dsec));
    s_dsec_ok = false;
    s_entry = -1;
    s_entry_flags = 0;
}

const uint8_t *sg_profile_test_pmk(void)
{
#if CONFIG_SIMPLEGO_TEST_LINK_PASTE
    return s_open ? s_pmk : NULL;
#else
    return NULL;
#endif
}

int64_t sg_profile_last_check_us(void)
{
    return s_last_check_us;
}

/* ---- records and files of the open profile (sg_profile_keys.h) ---- */

bool sg_profile_rec_name(const char *logical, char out[16])
{
    if (!s_open || !logical) return false;
    uint8_t h[32];
    char in[40];
    int n = snprintf(in, sizeof(in), "rec:%s", logical);
    if (n <= 0 || n >= (int)sizeof(in) || hmac(s_kname, (const uint8_t *)in, (size_t)n, h) != 0) return false;
    out[0] = 'r';
    char hx[65];
    hex(h, 7, hx);
    memcpy(out + 1, hx, 14);
    out[15] = '\0';
    return true;
}

static int seal_with(const uint8_t key[32], const char *ad, const void *pt, size_t len, uint8_t *out)
{
    uint8_t *nonce = out, *ct = out + ENT_NONCE;
    if (rnd(nonce, ENT_NONCE) != 0) return -1;
    return crypto_aead_xchacha20poly1305_ietf_encrypt(ct, NULL, pt, len, (const uint8_t *)ad, strlen(ad),
                                                      NULL, nonce, key);
}

static int open_with(const uint8_t key[32], const char *ad, const uint8_t *in, size_t in_len, void *pt)
{
    if (in_len < SG_SEAL_OVERHEAD) return -1;
    return crypto_aead_xchacha20poly1305_ietf_decrypt(pt, NULL, NULL, in + ENT_NONCE, in_len - ENT_NONCE,
                                                      (const uint8_t *)ad, strlen(ad), in, key);
}

/* the associated data of a record in the form of sg_rec_form.h */
static void rec_ad(const char *stored, char ad[sizeof(SG_REC_AD) + 16])
{
    snprintf(ad, sizeof(SG_REC_AD) + 16, SG_REC_AD "%s", stored);
}

static int rec_seal_with(const uint8_t key[32], const char *stored, const void *data, size_t len, uint8_t *out)
{
    char ad[sizeof(SG_REC_AD) + 16];
    if (len > SG_REC_DATA_MAX) return -1;
    rec_ad(stored, ad);
    uint8_t *p = out + ENT_NONCE;
    sg_rec_fill(p, data, len);
    if (seal_with(key, ad, p, sg_rec_size(len) - SG_REC_SEAL, out) == 0) return 0;
    sodium_memzero(p, sg_rec_size(len) - SG_REC_SEAL);
    return -1;
}

/* *old (may be NULL): it has the form of before Phone 39 */
static int rec_open_with(const uint8_t key[32], const char *stored, uint8_t *buf, size_t n, uint8_t **pt, size_t *len,
                         bool *old)
{
    if (n < SG_REC_SEAL) return -1;
    uint8_t *p = buf + ENT_NONCE;
    char ad[sizeof(SG_REC_AD) + 16];
    rec_ad(stored, ad);
    /* only checked first: opened with the wrong form it would be zeroed */
    bool is_new = sg_rec_size_ok(n) && open_with(key, ad, buf, n, NULL) == 0;
    if (old) *old = !is_new;
    if (open_with(key, is_new ? ad : stored, buf, n, p) != 0) return -1;
    *len = n - SG_REC_SEAL;
    *pt = is_new ? sg_rec_data(p, *len, len) : p;
    return *pt ? 0 : -1;
}

int sg_profile_rec_seal(const char *stored, const void *pt, size_t len, uint8_t *out)
{
    return s_open ? rec_seal_with(s_krec, stored, pt, len, out) : -1;
}

int sg_profile_rec_open(const char *stored, uint8_t *buf, size_t n, uint8_t **pt, size_t *len)
{
    return s_open ? rec_open_with(s_krec, stored, buf, n, pt, len, NULL) : -1;
}

static bool file_name_with(const uint8_t kname[32], const char *logical, char out[13])
{
    const char *dot = strrchr(logical, '.');
    size_t base = dot ? (size_t)(dot - logical) : strlen(logical);
    const char *ext = dot ? dot + 1 : "bin";
    char in[40];
    if (base + 5 >= sizeof(in) || strlen(ext) > 3) return false;
    memcpy(in, "file:", 5);
    memcpy(in + 5, logical, base);
    uint8_t h[32];
    if (hmac(kname, (const uint8_t *)in, base + 5, h) != 0) return false;
    char hx[9];
    hex(h, 4, hx);
    size_t el = strlen(ext);
    memcpy(out, hx, 8);
    out[8] = '.';
    memcpy(out + 9, ext, el);
    out[9 + el] = '\0';
    return true;
}

bool sg_profile_file_name(const char *logical, char out[13])
{
    return s_open && logical && file_name_with(s_kname, logical, out);
}

int sg_profile_file_seal(const char *name83, const void *pt, size_t len, uint8_t *out)
{
    return s_open ? seal_with(s_kfile, name83, pt, len, out) : -1;
}

int sg_profile_file_open(const char *name83, const uint8_t *in, size_t in_len, void *pt)
{
    return s_open ? open_with(s_kfile, name83, in, in_len, pt) : -1;
}

int sg_profile_store_key(uint64_t id, uint8_t key[32])
{
    if (!s_open || !key) return -1;
    uint8_t in[5 + 8];
    memcpy(in, "blob:", 5);
    for (int i = 0; i < 8; i++) in[5 + i] = (uint8_t)(id >> (8 * i));
    return hmac(s_kstore, in, sizeof(in), key);
}

/* A record of another profile (pmk), written while this one is open: the
 * new emergency profile gets its name this way */
static bool rec_name_for(const uint8_t pmk[32], const char *logical, char stored[16])
{
    uint8_t kname[32], h[32];
    char in[40], hx[65];
    int n = snprintf(in, sizeof(in), "rec:%s", logical);
    bool ok = hkdf(pmk, "simplego-profile-name-v1", kname) == 0 && hmac(kname, (const uint8_t *)in, (size_t)n, h) == 0;
    if (ok) {
        stored[0] = 'r';
        hex(h, 7, hx);
        memcpy(stored + 1, hx, 14);
        stored[15] = '\0';
    }
    sodium_memzero(kname, sizeof(kname));
    return ok;
}

static int rec_write_for(const uint8_t pmk[32], const char *logical, const void *data, size_t len)
{
    uint8_t krec[32];
    char stored[16];
    int rc = -1;
    uint8_t *buf = malloc(sg_rec_size(len));
    if (buf && rec_name_for(pmk, logical, stored) && hkdf(pmk, "simplego-profile-record-v1", krec) == 0 &&
        rec_seal_with(krec, stored, data, len, buf) == 0 &&
        smp_storage_rec_raw_set(stored, buf, sg_rec_size(len)) == ESP_OK) {
        rc = 0;
    }
    if (buf) {
        sodium_memzero(buf, sg_rec_size(len));
        free(buf);
    }
    sodium_memzero(krec, sizeof(krec));
    return rc;
}

static void rec_erase_for(const uint8_t pmk[32], const char *logical)
{
    char stored[16];
    if (rec_name_for(pmk, logical, stored)) smp_storage_rec_raw_erase(stored);
}

/* ============================================================
 * Migration of plaintext state (docs, section 11)
 * ============================================================ */

static void migrate_plain(void)
{
    char (*names)[16] = NULL;
    int n = smp_storage_plain_list(&names);
    int moved = 0, failed = 0;
    for (int i = 0; i < n; i++) {
        uint8_t *buf = NULL;
        size_t len = 0;
        if (smp_storage_plain_get(names[i], &buf, &len) != ESP_OK) {
            failed++;
            continue;
        }
        uint8_t *back = malloc(len ? len : 1);
        size_t got = 0;
        bool ok = back && smp_storage_save_blob(names[i], buf, len) == ESP_OK &&
                  smp_storage_load_blob(names[i], back, len, &got) == ESP_OK && got == len &&
                  memcmp(back, buf, len) == 0;
        if (ok && smp_storage_plain_erase(names[i]) == ESP_OK) {
            moved++;
        } else {
            failed++;
        }
        sodium_memzero(buf, len);
        free(buf);
        if (back) {
            sodium_memzero(back, len);
            free(back);
        }
    }
    free(names);
    if (n > 0) {
        ESP_LOGW(TAG, "migration: %d plaintext record(s) moved into the profile, %d failed", moved, failed);
    }
}

void sg_profile_migrate_history_files(void)
{
    if (!s_open || !smp_storage_sd_available()) return;
    static const char *const ext[] = { "bin", "old", "tmp" };
    int moved = 0;
    mkdir("/sdcard/simplego", 0755);
    mkdir(SG_PROFILE_DATA_DIR, 0755);
    /* one look at the old directory first: each of the 384 names below
     * costs an SD read, about 570 ms on every unlock (Phone 15c) */
    DIR *d = opendir("/sdcard/simplego/msgs");
    if (!d) return;
    bool any = false;
    struct dirent *de;
    while (!any && (de = readdir(d)) != NULL) any = strncasecmp(de->d_name, "chat_", 5) == 0;
    closedir(d);
    if (!any) return;
    for (int slot = 0; slot < 128; slot++) {
        for (int k = 0; k < 3; k++) {
            char from[64], to[64], logical[16], n83[13];
            snprintf(from, sizeof(from), "/sdcard/simplego/msgs/chat_%02X.%s", slot, ext[k]);
            struct stat st;
            if (stat(from, &st) != 0) continue;
            snprintf(logical, sizeof(logical), "chat_%02X.%s", slot, ext[k]);
            if (!sg_profile_file_name(logical, n83)) continue;
            snprintf(to, sizeof(to), "%s/%s", SG_PROFILE_DATA_DIR, n83);
            remove(to);
            if (rename(from, to) == 0) moved++;
        }
    }
    if (moved) ESP_LOGW(TAG, "migration: %d history file(s) moved to keyed names", moved);
}

/* ============================================================
 * Boot
 * ============================================================ */

/* The first key store, on a device that is new (device_is_new). The note
 * comes first and goes last: with it, a start that a power cut ended half
 * way is begun again. */
static int ks_create(void)
{
    uint8_t one = 1;
    if (smp_storage_save_blob_sync(MAKING_KEY, &one, 1) != ESP_OK) return -1;
    if (dsec_find() != 1) {
        if (rnd(s_dsec, sizeof(s_dsec)) != 0 ||
            smp_storage_save_blob_sync(DEV_SECRET_KEY, s_dsec, sizeof(s_dsec)) != ESP_OK) {
            sodium_memzero(s_dsec, sizeof(s_dsec));
            return -1;
        }
        s_dsec_ok = true;
        ESP_LOGI(TAG, "device secret created");
    }
    if (!sg_transport_mode_settle()) return -1;
    ks_t ks;
    memset(&ks, 0, sizeof(ks));
    memcpy(ks.magic, KS_MAGIC, 4);
    ks.version = KS_VERSION;
    ks.opslimit = KS_OPSLIMIT;
    ks.memlimit_kib = KS_MEMLIMIT_KIB;
    uint8_t pmk[32], coin = 0;
    int rc = rnd(ks.common_salt, sizeof(ks.common_salt));
    for (int i = 0; rc == 0 && i < KS_ENTRIES; i++) rc = entry_random(&ks.e[i]);
    if (rc == 0) rc = rnd(pmk, sizeof(pmk));
    if (rc == 0) rc = rnd(&coin, 1);
    /* the first profile goes into either slot: a slot's position says
     * nothing about which profile it holds */
    int entry = primary_of_slot(coin & 1);
    s_ks = ks;      /* derive_x reads the common salt (not used without calc) */
    if (rc == 0) rc = entry_new(&ks, entry, SG_LOCK_KIND_NONE, NULL, pmk, 0, NULL);
    if (rc == 0) rc = ks_write(&ks);
    if (rc == 0) rc = profile_open(pmk, entry, 0);
    sodium_memzero(pmk, sizeof(pmk));
    sodium_memzero(&ks, sizeof(ks));
    if (rc == 0) {
        copies_settle(true);
        ESP_LOGW(TAG, "key store created (no lock)");
    }
    return rc;
}

/* Something is stored and cannot be read: nothing is written or erased.
 * Where the calculator was the lock it stands there, and only calculates
 * for as long as this lasts. */
static sg_profile_boot_t unreadable(const char *what)
{
    bool calc = (s_ks_valid ? kind_of(s_ks.flags) : kind_left()) == SG_LOCK_KIND_CALC;
    ESP_LOGE(TAG, "the %s cannot be read: nothing opens, nothing is written", what);
    return calc ? SG_PROFILE_LOCKED : SG_PROFILE_UNREADABLE;
}

sg_profile_boot_t sg_profile_boot(void)
{
    bool nvs = smp_storage_init() == ESP_OK;
    if (!ks_read()) {
        if (!nvs || !device_is_new()) return unreadable("key store");
        if (ks_create() != 0) {
            ESP_LOGE(TAG, "key store not created");
            return SG_PROFILE_FAILED;
        }
        migrate_plain();
        return SG_PROFILE_OPEN;
    }
    if (!nvs) return unreadable("NVS");
    if (dsec_find() != 1) return unreadable("device secret");
    copies_settle(false);
    if (s_ks.flags & KS_FLAGS_LOCK) {
        ESP_LOGI(TAG, "%s on: locked", s_ks.flags & KS_FLAG_CALC ? "calculator" : "PIN");
        return SG_PROFILE_LOCKED;
    }
    /* both primary entries, always both */
    int hit = -1;
    uint8_t pmk[32], p[32], kek[32], f = 0, hf = 0;
    for (int slot = 0; slot < 2; slot++) {
        int i = primary_of_slot(slot);
        if (kek_nocalc(s_ks.e[i].salt, kek) == 0 && entry_open(&s_ks.e[i], i, kek, p, &f) == 0 && hit < 0) {
            hit = i;
            hf = f;
            memcpy(pmk, p, 32);
        }
    }
    sodium_memzero(kek, sizeof(kek));
    sodium_memzero(p, sizeof(p));
    if (hit < 0) {
        ESP_LOGE(TAG, "key store: no entry opens without a lock");
        return SG_PROFILE_FAILED;
    }
    int rc = profile_open(pmk, hit, hf);
    sodium_memzero(pmk, sizeof(pmk));
    if (rc != 0) return SG_PROFILE_FAILED;
    if (s_dsec_other) copies_settle(true);
    migrate_plain();
    return SG_PROFILE_OPEN;
}

/* ============================================================
 * Calculations
 * ============================================================ */

bool sg_profile_candidate(const char *s)
{
    if (!s) return false;
    size_t n = strlen(s);
    if (n < 3 || n > SG_CALC_MAX) return false;
    size_t i = 0, a = 0, b = 0;
    while (i < n && s[i] >= '0' && s[i] <= '9') { i++; a++; }
    if (!a || i >= n || !strchr("+-*/", s[i])) return false;
    i++;
    while (i < n && s[i] >= '0' && s[i] <= '9') { i++; b++; }
    return b > 0 && i == n;
}

int sg_profile_calc_digits(const char *s)
{
    if (!sg_profile_candidate(s)) return 0;
    size_t a = strcspn(s, "+-*/");
    size_t b = strlen(s) - a - 1;
    return (int)(a < b ? a : b);
}

bool sg_profile_pin_candidate(const char *s)
{
    size_t n = s ? strspn(s, "0123456789") : 0;
    return n >= SG_PIN_MIN && n <= SG_PIN_MAX && s[n] == '\0';
}

/* ---- wrong PINs: counted before the check, so a reset in the middle of
 * one does not give it back; the right one sets the count to 0 ---- */

static int pin_wrong(void)
{
    if (s_pin_wrong < 0) {
        uint8_t n = 0;
        size_t len = 0;
        esp_err_t e = smp_storage_load_blob(PIN_WRONG_KEY, &n, 1, &len);
        s_pin_wait_from = esp_timer_get_time();     /* no clock says how long the device was off */
        if (e == ESP_OK && len == 1) s_pin_wrong = n;
        else if (e == ESP_ERR_NVS_NOT_FOUND && sg_profile_lock_kind() != SG_LOCK_KIND_PIN) s_pin_wrong = 0;
        else s_pin_wrong = SG_PIN_FREE;             /* not readable, or gone (a PIN always has one): the first wait */
    }
    return s_pin_wrong;
}

static bool pin_wrong_store(int n)
{
    uint8_t v = (uint8_t)(n > 250 ? 250 : n);
    smp_storage_replace(PIN_WRONG_KEY);             /* counted on from the first wait, if it did not read */
    if (smp_storage_save_blob_sync(PIN_WRONG_KEY, &v, 1) != ESP_OK) return false;
    s_pin_wrong = v;
    return true;
}

uint32_t sg_profile_pin_wait_ms(void)
{
    int64_t left = (int64_t)sg_pin_wait_s(pin_wrong()) * 1000 - (esp_timer_get_time() - s_pin_wait_from) / 1000;
    return left > 0 ? (uint32_t)left : 0;
}

/* One check of what was typed against the present lock */
static int check_typed(const char *typed, int *hit, uint8_t pmk[32], uint8_t *f, uint8_t kek[32])
{
    sg_lock_kind_t kind = sg_profile_lock_kind();
    *hit = -1;
    if (dsec_find() != 1) return -1;                /* nothing can be checked without it, and nothing is counted */
    if (kind != SG_LOCK_KIND_PIN) {
        if (!sg_profile_candidate(typed)) return 0;
        int rt = try_all(SG_LOCK_KIND_CALC, typed, hit, pmk, f, kek);
        return rt == 0 || rt == SG_PROFILE_NOMEM ? rt : -1;
    }
    if (!sg_profile_pin_candidate(typed)) return 0;
    if (sg_profile_pin_wait_ms() > 0) return SG_PROFILE_WAIT;
    int before = pin_wrong();
    if (!pin_wrong_store(before + 1)) return -1;        /* not counted: not checked */
    int rt = try_all(kind, typed, hit, pmk, f, kek);
    if (rt != 0) {
        pin_wrong_store(before);                        /* it was not checked */
        return rt == SG_PROFILE_NOMEM ? rt : -1;
    }
    s_pin_wait_from = esp_timer_get_time();
    if (*hit >= 0) pin_wrong_store(0);
    return 0;
}

int sg_profile_unlock(const char *calc)
{
    if (s_open || smp_storage_init() != ESP_OK) return -1;
    if (!s_ks_valid && !ks_read()) return -1;       /* asked again every time: it may answer now */
    int hit;
    uint8_t pmk[32], f = 0, kek[32];
    int rt = check_typed(calc, &hit, pmk, &f, kek);
    if (rt != 0) return rt;
    ESP_LOGI(TAG, "unlock check: %lld ms", (long long)(s_last_check_us / 1000));
    if (hit < 0) {
        sodium_memzero(kek, sizeof(kek));
        return 0;
    }
    int rc = 0;
    if (f & EF_ERASE_OTHER) {
        /* the emergency calculation with "erase": the other slot is
         * replaced by random bytes before anything else; the entry loses
         * the flag (and the mark of an emergency profile: it is the only
         * profile now) */
        ks_t ks = s_ks;
        int other = slot_of(hit) ^ 1;
        uint8_t nf = 0;
        rc = entry_random(&ks.e[primary_of_slot(other)]);
        if (rc == 0) rc = entry_random(&ks.e[primary_of_slot(other) + 1]);
        if (rc == 0) rc = entry_seal(&ks.e[hit], hit, kek, pmk, nf);
        /* Phone 38: the note about what is left to clean up first. Behind
         * the write, a power cut between the two would leave the records and
         * files of the erased profile for ever. */
        uint8_t one = 1;
        if (rc == 0) rec_write_for(pmk, CLEANUP_REC, &one, 1);
        if (rc == 0) rc = ks_write(&ks);
        sodium_memzero(&ks, sizeof(ks));
        if (rc != 0) {
            rec_erase_for(pmk, CLEANUP_REC);
            ESP_LOGE(TAG, "erase of the other slot failed");
        } else {
            f = nf;
            s_cleanup_pending = true;
        }
    }
    sodium_memzero(kek, sizeof(kek));
    if (rc == 0) rc = profile_open(pmk, hit, f);
    sodium_memzero(pmk, sizeof(pmk));
    if (rc == 0) copies_settle(true);
    if (rc == 0 && s_cleanup_pending) {
        uint8_t one = 1;
        smp_storage_save_blob_sync(CLEANUP_REC, &one, 1);
    }
    return rc == 0 ? 1 : -1;
}

int sg_profile_check(const char *calc)
{
    if (!s_open) return -1;
    int hit;
    uint8_t pmk[32], f;
    int rt = check_typed(calc, &hit, pmk, &f, NULL);
    if (rt != 0) return rt;
    int mine = hit >= 0 && slot_of(hit) == slot_of(s_entry) && sodium_memcmp(pmk, s_pmk, 32) == 0;
    sodium_memzero(pmk, sizeof(pmk));
    return mine;
}

int sg_profile_calc_taken(const char *calc)
{
    if (!s_ks_valid) return -1;
    if (!sg_profile_candidate(calc)) return 0;
    int hit;
    uint8_t pmk[32], f;
    int rt = try_all(SG_LOCK_KIND_CALC, calc, &hit, pmk, &f, NULL);
    if (rt != 0) return rt == SG_PROFILE_NOMEM ? rt : -1;
    sodium_memzero(pmk, sizeof(pmk));
    return hit >= 0;
}

int sg_profile_calc_classify(const char *calc)
{
    if (!s_ks_valid) return -1;
    if (!sg_profile_candidate(calc)) return 0;
    int hit;
    uint8_t pmk[32], f;
    int rt = try_all(SG_LOCK_KIND_CALC, calc, &hit, pmk, &f, NULL);
    if (rt != 0) return rt == SG_PROFILE_NOMEM ? rt : -1;
    int r = 0;
    if (hit >= 0) {
        r = (s_open && slot_of(hit) == slot_of(s_entry) && sodium_memcmp(pmk, s_pmk, 32) == 0) ? 1 : 2;
    }
    sodium_memzero(pmk, sizeof(pmk));
    return r;
}

/* 1: there is one, 0: there is none, -1: it cannot be read. Without knowing
 * it nothing may go into the other slot: the emergency profile is there. */
static int emg_load(emg_rec_t *r)
{
    size_t len = 0;
    esp_err_t e = smp_storage_load_blob(EMG_REC, r, sizeof(*r), &len);
    if (e == ESP_OK && len == sizeof(*r) && r->version == 1 && r->entry < KS_ENTRIES) return 1;
    return e == ESP_ERR_NVS_NOT_FOUND ? 0 : -1;
}

int sg_profile_calc_set(const char *calc)
{
    if (!s_open || !sg_profile_candidate(calc)) return -1;
    ks_t ks = s_ks;
    int prim = primary_of_slot(slot_of(s_entry));
    uint8_t flags = s_entry_flags & EF_SECONDARY;
    int rc = entry_new(&ks, prim, SG_LOCK_KIND_CALC, calc, s_pmk, flags, NULL);
    ks.flags = (uint8_t)((ks.flags & ~KS_FLAGS_LOCK) | KS_FLAG_CALC);       /* a PIN ends here */
    if (rc == 0) rc = ks_write(&ks);
    sodium_memzero(&ks, sizeof(ks));
    if (rc == 0) {
        s_entry = prim;
        s_entry_flags = flags;
        ESP_LOGI(TAG, "calculation set");
    }
    return rc;
}

/* the open profile's primary entry under a new lock; the other entries stay */
static int lock_change(sg_lock_kind_t kind, const char *typed)
{
    ks_t ks = s_ks;
    int prim = primary_of_slot(slot_of(s_entry));
    uint8_t flags = s_entry_flags & EF_SECONDARY;
    int rc = entry_new(&ks, prim, kind, typed, s_pmk, flags, NULL);
    ks.flags = (uint8_t)((ks.flags & ~KS_FLAGS_LOCK) | (kind == SG_LOCK_KIND_PIN ? KS_FLAG_PIN : 0));
    if (rc == 0) rc = ks_write(&ks);
    sodium_memzero(&ks, sizeof(ks));
    if (rc == 0) {
        s_entry = prim;
        s_entry_flags = flags;
        pin_wrong_store(0);
    }
    return rc;
}

int sg_profile_pin_set(const char *pin)
{
    if (!s_open || sg_profile_calc_enabled() || !sg_profile_pin_candidate(pin)) return -1;
    int rc = lock_change(SG_LOCK_KIND_PIN, pin);
    if (rc == 0) ESP_LOGI(TAG, "PIN set");
    return rc;
}

int sg_profile_pin_off(void)
{
    if (!s_open || sg_profile_lock_kind() != SG_LOCK_KIND_PIN) return -1;
    int rc = lock_change(SG_LOCK_KIND_NONE, NULL);
    if (rc == 0) ESP_LOGI(TAG, "PIN off");
    return rc;
}

/* Lines that would tell someone at the serial console that a profile was
 * erased (the emergency calculation was entered): test builds only */
#if CONFIG_SIMPLEGO_TEST_LINK_PASTE
#define TEST_LOGI(...) ESP_LOGI(TAG, __VA_ARGS__)
#else
#define TEST_LOGI(...) do { if (0) ESP_LOGI(TAG, __VA_ARGS__); } while (0)
#endif

/* Records and files that the open profile cannot read are removed in the
 * background (they belong to an erased profile) */
static void cleanup_task(void *arg);

int sg_profile_calc_off(bool erase_emergency)
{
    if (!s_open) return -1;
    ks_t ks = s_ks;
    int prim = primary_of_slot(slot_of(s_entry));
    uint8_t flags = s_entry_flags & EF_SECONDARY;
    emg_rec_t emg;
    int e = emg_load(&emg);
    if (e < 0 && erase_emergency) return -1;        /* it would stay, and nobody would know */
    bool has_emg = e == 1;
    bool other_slot = has_emg && slot_of(emg.entry) != slot_of(prim);
    int rc = entry_new(&ks, prim, SG_LOCK_KIND_NONE, NULL, s_pmk, flags, NULL);
    if (rc == 0 && has_emg && erase_emergency) {
        rc = entry_random(&ks.e[emg.entry]);
        if (rc == 0 && other_slot) rc = entry_random(&ks.e[emg.entry + 1]);
    }
    ks.flags &= (uint8_t)~KS_FLAG_CALC;
    /* as in sg_profile_unlock: the note first */
    bool clean = has_emg && erase_emergency && other_slot;
    uint8_t one = 1;
    if (rc == 0 && clean) smp_storage_save_blob_sync(CLEANUP_REC, &one, 1);
    if (rc == 0) rc = ks_write(&ks);
    sodium_memzero(&ks, sizeof(ks));
    sodium_memzero(&emg, sizeof(emg));
    if (rc != 0) {
        if (clean) smp_storage_delete(CLEANUP_REC);
        return -1;
    }
    s_entry = prim;
    s_entry_flags = flags;
    if (has_emg && erase_emergency) {
        smp_storage_delete(EMG_REC);
        if (other_slot) {
            s_cleanup_pending = true;
            sg_profile_start_cleanup();
        }
    }
    ESP_LOGI(TAG, "calculator off");
    return 0;
}

bool sg_profile_emergency_is_set(void)
{
    emg_rec_t r;
    bool ok = s_open && emg_load(&r) != 0;
    sodium_memzero(&r, sizeof(r));
    return ok;
}

bool sg_profile_emergency_erases(void)
{
    emg_rec_t r;
    bool erase = s_open && emg_load(&r) == 1 && r.erase;
    sodium_memzero(&r, sizeof(r));
    return erase;
}

int sg_profile_emergency_set(const char *calc, bool erase)
{
    if (!s_open || !(s_ks.flags & KS_FLAG_CALC) || !sg_profile_candidate(calc)) return -1;
    if (sg_profile_emergency_is_set()) return -1;
    ks_t ks = s_ks;
    emg_rec_t r = { .version = 1, .erase = erase ? 1 : 0 };
    int rc;
    if (s_entry_flags & EF_SECONDARY) {
        /* an emergency profile: a second calculation for itself; the other
         * slot may hold the real profile and is never touched */
        r.entry = (uint8_t)(primary_of_slot(slot_of(s_entry)) + 1);
        rc = entry_new(&ks, r.entry, SG_LOCK_KIND_CALC, calc, s_pmk, EF_SECONDARY, r.kek);
        if (rc == 0) rc = ks_write(&ks);
    } else {
        int other = slot_of(s_entry) ^ 1;
        uint8_t pmk_b[32];
        r.entry = (uint8_t)primary_of_slot(other);
        rc = rnd(pmk_b, sizeof(pmk_b));
        if (rc == 0) rc = entry_new(&ks, r.entry, SG_LOCK_KIND_CALC, calc, pmk_b,
                                    EF_SECONDARY | (erase ? EF_ERASE_OTHER : 0), r.kek);
        if (rc == 0) rc = entry_random(&ks.e[r.entry + 1]);
        if (rc == 0) rc = ks_write(&ks);
        if (rc == 0) {
            /* it looks like this profile: same name, nothing else */
            char name[32];
            storage_get_display_name(name, sizeof(name));
            if (storage_has_display_name()) rec_write_for(pmk_b, "user_name", name, strlen(name));
            uint8_t one = 1;
            rec_write_for(pmk_b, NEW_REC, &one, 1);
            sodium_memzero(name, sizeof(name));
        }
        sodium_memzero(pmk_b, sizeof(pmk_b));
    }
    if (rc == 0 && smp_storage_save_blob_sync(EMG_REC, &r, sizeof(r)) != ESP_OK) rc = -1;
    sodium_memzero(&ks, sizeof(ks));
    sodium_memzero(&r, sizeof(r));
    if (rc == 0) ESP_LOGI(TAG, "emergency calculation set");
    return rc;
}

/* a note of one byte 1 that is there and reads: what it asks for may only
 * happen then */
static bool noted(const char *rec)
{
    uint8_t v = 0;
    size_t len = 0;
    return smp_storage_load_blob(rec, &v, 1, &len) == ESP_OK && len == 1 && v == 1;
}

bool sg_profile_is_new(void)
{
    return s_open && noted(NEW_REC);
}

void sg_profile_new_done(void)
{
    if (sg_profile_is_new()) smp_storage_delete(NEW_REC);
}

int sg_profile_emergency_set_mode(bool erase)
{
    emg_rec_t r;
    if (!s_open || emg_load(&r) != 1) return -1;
    int rc = 0;
    if (slot_of(r.entry) != slot_of(s_entry)) {
        /* reseal the emergency profile's entry with the new mode */
        ks_t ks = s_ks;
        uint8_t pmk[32], f = 0;
        rc = entry_open(&ks.e[r.entry], r.entry, r.kek, pmk, &f);
        if (rc == 0) {
            f = (uint8_t)((f & ~EF_ERASE_OTHER) | (erase ? EF_ERASE_OTHER : 0));
            rc = entry_seal(&ks.e[r.entry], r.entry, r.kek, pmk, f);
        }
        /* a note an interrupted erase left: from now on nothing is erased */
        if (rc == 0 && !erase) rec_erase_for(pmk, CLEANUP_REC);
        if (rc == 0) rc = ks_write(&ks);
        sodium_memzero(pmk, sizeof(pmk));
        sodium_memzero(&ks, sizeof(ks));
        if (rc != 0) ESP_LOGW(TAG, "emergency mode not changed (its calculation was changed)");
    }
    if (rc == 0) {
        r.erase = erase ? 1 : 0;
        if (smp_storage_save_blob_sync(EMG_REC, &r, sizeof(r)) != ESP_OK) rc = -1;
    }
    sodium_memzero(&r, sizeof(r));
    return rc;
}

/* ============================================================
 * Cleanup after an erase (docs, section 8.2)
 * ============================================================ */

static bool own_file(const char *name, char (*own)[13], int n_own)
{
    for (int i = 0; i < n_own; i++) {
        if (strcasecmp(own[i], name) == 0) return true;
    }
    return false;
}

/* CLEAN_LATER: asked again in this run; CLEAN_NO_CARD: at the next start
 * (the files are on the card that is not there) */
typedef enum { CLEAN_DONE, CLEAN_LATER, CLEAN_NO_CARD } clean_t;
static clean_t cleanup_files(void)
{
    if (!smp_storage_sd_available()) return CLEAN_NO_CARD;
    /* the directory first, then the names that are ours: a file made in
     * between is ours and comes after its name exists */
    enum { MAX_FILES = 8192 };
    char (*files)[13] = heap_caps_calloc(MAX_FILES, 13, MALLOC_CAP_SPIRAM);
    if (!files) return CLEAN_LATER;
    int n = 0;
    if (sg_platform_storage_lock(3000)) {
        DIR *d = opendir(SG_PROFILE_DATA_DIR);
        struct dirent *de;
        while (d && (de = readdir(d)) && n < MAX_FILES) {
            size_t nl = strlen(de->d_name);
            if (de->d_name[0] == '.' || nl > 12) continue;   /* not an 8.3 name of ours */
            memcpy(files[n++], de->d_name, nl + 1);
        }
        if (d) closedir(d);
        sg_platform_storage_unlock();
    }
    /* ours: the history files of every contact slot, the vault's notes,
     * the file index and every stored file */
    enum { EXTS = 5, MAX_OWN = 128 * EXTS + 256 + 1 + 10 + SG_FILES_BLOBS_MAX +
           2048 + 2 * SG_APP_STORE_RECORDS };   /* the notes and their helper; the index's three files with
                                                 * theirs; parts of descriptions; the Apps' records */
    char (*own)[13] = heap_caps_calloc(MAX_OWN, 13, MALLOC_CAP_SPIRAM);
    int n_own = 0;
    static const char *const ext[EXTS] = { "bin", "old", "tmp", "jnl", "spr" };    /* smp_history.c */
    for (int slot = 0; own && slot < 128; slot++) {
        for (int k = 0; k < EXTS; k++) {
            char logical[16];
            snprintf(logical, sizeof(logical), "chat_%02X.%s", slot, ext[k]);
            if (sg_profile_file_name(logical, own[n_own])) n_own++;
        }
    }
    /* a list of our own files that cannot be read: nobody knows then which
     * files are the other profile's */
    int k = own ? sg_vault_own_files(own + n_own, MAX_OWN - n_own) : -1;
    n_own += k > 0 ? k : 0;
#if CONFIG_SIMPLEGO_FILES
    if (k >= 0) k = sg_files_own_files(own + n_own, MAX_OWN - n_own);
    n_own += k > 0 ? k : 0;
    if (k >= 0) k = sg_filewait_own_files(own + n_own, MAX_OWN - n_own);
    n_own += k > 0 ? k : 0;
#endif
    if (k >= 0) k = sg_app_store_own_files(own + n_own, MAX_OWN - n_own);
    n_own += k > 0 ? k : 0;
    if (k < 0) {
        if (own) heap_caps_free(own);
        heap_caps_free(files);
        return CLEAN_LATER;
    }
    int removed = 0, left = 0;
    for (int i = 0; i < n && !s_cleanup_stop; i++) {
        if (own_file(files[i], own, n_own)) continue;
        char path[64];
        snprintf(path, sizeof(path), "%s/%s", SG_PROFILE_DATA_DIR, files[i]);
        if (!sg_platform_storage_lock(3000)) {
            left++;
            continue;
        }
        /* Phone 39: as every other deletion: the first block (a salt, a nonce,
         * a stream header) without which the rest cannot be read. The erased
         * profile's keys are gone already. Overwriting files of hundreds of
         * megabytes in full held up a lock, which waits for the file at hand */
        if (sg_cardfile_destroy(path)) removed++;
        else left++;
        sg_platform_storage_unlock();
        vTaskDelay(1);
    }
    heap_caps_free(own);
    heap_caps_free(files);
    TEST_LOGI("cleanup: %d file(s) of an erased profile removed", removed);
    /* the card did not take one: again later, the erase stays noted */
    return left ? CLEAN_LATER : CLEAN_DONE;
}

/* A record that was read whole and does not open with the open profile's
 * key: 1 another profile's, 0 ours or not known now */
static int rec_of_other(const char *name)
{
    for (int t = 0; t < READ_TRIES; t++) {
        uint8_t *buf = NULL, *pt;
        size_t len = 0, n;
        if (smp_storage_rec_raw_get(name, &buf, &len) != ESP_OK) return 0;
        bool mine = sg_profile_rec_open(name, buf, len, &pt, &n) == 0;
        sodium_memzero(buf, len);
        free(buf);
        if (mine) return 0;
    }
    return 1;
}

static void cleanup_records(void)
{
    char (*names)[16] = NULL;
    int n = smp_storage_rec_list(&names);
    int removed = 0;
    for (int i = 0; i < n && !s_cleanup_stop; i++) {
        if (rec_of_other(names[i]) && smp_storage_rec_raw_erase(names[i]) == ESP_OK) removed++;
        if (i % 16 == 15) vTaskDelay(1);
    }
    free(names);
    TEST_LOGI("cleanup: %d record(s) of an erased profile removed", removed);
}

/* ============================================================
 * Records of the form before Phone 39 (sg_rec_form.h)
 * ============================================================ */

typedef struct {
    uint8_t key[2][32];     /* the open profile's; the emergency profile's, if this one set it */
    int keys;
    int done;
} pad_t;

/* one record, sealed anew in the other form (smp_storage_rec_change) */
static bool pad_one(const char *stored, uint8_t *raw, size_t n, uint8_t **out, size_t *out_n, void *ctx)
{
    pad_t *p = ctx;
    uint8_t *copy = malloc(n), *pt = NULL;
    size_t len = 0;
    bool ok = false, old = false;
    for (int k = 0; copy && k < p->keys && !ok; k++) {
        memcpy(copy, raw, n);
        ok = rec_open_with(p->key[k], stored, copy, n, &pt, &len, &old) == 0;
        if (!ok) continue;
        *out_n = sg_rec_size(len);
        *out = old ? malloc(*out_n) : NULL;
        if (*out && rec_seal_with(p->key[k], stored, pt, len, *out) != 0) {
            free(*out);
            *out = NULL;
        }
        p->done += *out != NULL;
    }
    if (copy) {
        sodium_memzero(copy, n);
        free(copy);
    }
    return *out != NULL;
}

/* The emergency profile this one set, while nobody has opened it, has records
 * too, and the open profile can reach its key (it changes its mode the same
 * way). Records of a profile whose key is not at hand stay until that one is
 * opened. */
static void pad_keys(pad_t *p)
{
    emg_rec_t r;
    uint8_t pmk[32], f = 0;
    memcpy(p->key[0], s_krec, 32);
    p->keys = 1;
    if (emg_load(&r) == 1 && slot_of(r.entry) != slot_of(s_entry) &&
        entry_open(&s_ks.e[r.entry], r.entry, r.kek, pmk, &f) == 0 &&
        hkdf(pmk, "simplego-profile-record-v1", p->key[1]) == 0) p->keys = 2;
    sodium_memzero(pmk, sizeof(pmk));
    sodium_memzero(&r, sizeof(r));
}

/* Once per profile, after it has loaded: every record that has a length of
 * its own is sealed again in the new form. Each is replaced by one write,
 * which is whole or not there, with the same content, and nobody else writes a
 * record meanwhile. A cut or a lock in between leaves some of each form; the
 * next opening goes on. */
static void pad_records(void)
{
    pad_t p = { 0 };
    char (*names)[16] = NULL;
    int n = smp_storage_rec_list(&names), failed = 0;
    pad_keys(&p);
    for (int i = 0; i < n && !s_cleanup_stop; i++) {
        int before = p.done;
        esp_err_t e = smp_storage_rec_change(names[i], pad_one, &p);
        /* no room, or the flash did not take a write: the rest is read as it
         * is, and the next opening goes on. After an error the NVS is not
         * asked to move more records about in this start. */
        if (e != ESP_OK) {
            failed++;
            break;
        }
        if (p.done != before) vTaskDelay(pdMS_TO_TICKS(20));    /* a flash write holds up the screen */
        else if (i % 16 == 15) vTaskDelay(1);
    }
    free(names);
    sodium_memzero(p.key, sizeof(p.key));
    TEST_LOGI("records: %d brought into the new form, %d failed", p.done, failed);
    uint8_t one = 1;
    if (n >= 0 && !failed && !s_cleanup_stop) smp_storage_save_blob_sync(PAD_REC, &one, 1);
}

static void cleanup_task(void *arg)
{
    (void)arg;
    /* after the profile has loaded */
    for (int i = 0; i < 30 && !s_cleanup_stop; i++) vTaskDelay(pdMS_TO_TICKS(100));
    if (!s_cleanup_stop && !noted(PAD_REC)) pad_records();
    /* asked for only now: an erase may have come meanwhile */
    if (s_cleanup_stop || !(s_cleanup_pending || noted(CLEANUP_REC))) {
        s_cleanup_running = false;
        vTaskDelete(NULL);
        return;
    }
    cleanup_records();
    /* a recovery of lost files may still be on its way (up to 10 minutes) */
    clean_t done = CLEAN_LATER;
    for (int i = 0; i < 300 && !s_cleanup_stop && done == CLEAN_LATER; i++) {
        if (i == 1) TEST_LOGI("cleanup: the open profile's own files are not known yet, %s", "none is removed");
        for (int k = 0; i && k < 20 && !s_cleanup_stop; k++) vTaskDelay(pdMS_TO_TICKS(100));
        if (!s_cleanup_stop) done = cleanup_files();
    }
    if (!s_cleanup_stop && done == CLEAN_DONE) {
        smp_storage_delete(CLEANUP_REC);
        s_cleanup_pending = false;
    }
    s_cleanup_running = false;
    vTaskDelete(NULL);
}

bool sg_profile_stop_cleanup(uint32_t timeout_ms)
{
    s_cleanup_stop = true;
    for (uint32_t t = 0; s_cleanup_running; t += 20) {
        if (t >= timeout_ms) return false;
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    /* the task deletes itself right after: its last code is not ours.
     * Phone 19h: only if one ran; this wait was 20 ms of every lock */
    if (s_cleanup_started) vTaskDelay(pdMS_TO_TICKS(20));
    return true;
}

void sg_profile_start_cleanup(void)
{
    if (!s_open || s_cleanup_running) return;
    if (!s_cleanup_pending && !noted(CLEANUP_REC) && noted(PAD_REC)) return;
    s_cleanup_running = true;
    s_cleanup_started = true;
    /* internal RAM stack: it writes NVS */
    if (xTaskCreatePinnedToCore(cleanup_task, "sg_cleanup", 6144, NULL, 1, NULL, 1) != pdPASS) {
        s_cleanup_running = false;
    }
}

/* ============================================================
 * Test builds: the serial console (sg_profile_keys.h)
 * ============================================================ */

#if CONFIG_SIMPLEGO_TEST_LINK_PASTE
#include "nvs.h"
#include "esp_attr.h"

/* A copy of the last opened master key and of its record key that
 * survives a restart (RTC memory, outside the scanned RAM): after a lock,
 * "ks scan" looks for them in RAM. Test builds only. */
RTC_NOINIT_ATTR static uint8_t s_test_pmk_copy[32];
RTC_NOINIT_ATTR static uint8_t s_test_krec_copy[32];
RTC_NOINIT_ATTR static uint8_t s_test_kstore_copy[32];     /* Phone 18: the file store's key */
RTC_NOINIT_ATTR static uint32_t s_test_pmk_magic;
#define TEST_PMK_MAGIC 0x504d4b31u

void sg_profile_test_keep(void)
{
    if (!s_open) return;
    memcpy(s_test_pmk_copy, s_pmk, 32);
    memcpy(s_test_krec_copy, s_krec, 32);
    memcpy(s_test_kstore_copy, s_kstore, 32);
    s_test_pmk_magic = TEST_PMK_MAGIC;
}

static void test_ls(void)
{
    static const char *const ns_list[] = { "simplego", SG_PROFILE_REC_NS };
    for (int k = 0; k < 2; k++) {
        nvs_iterator_t it = NULL;
        esp_err_t err = nvs_entry_find(NVS_DEFAULT_PART_NAME, ns_list[k], NVS_TYPE_ANY, &it);
        int n = 0;
        size_t total = 0;
        nvs_handle_t h;
        bool open = nvs_open(ns_list[k], NVS_READONLY, &h) == ESP_OK;
        while (err == ESP_OK) {
            nvs_entry_info_t info;
            nvs_entry_info(it, &info);
            size_t len = 0;
            if (open && info.type == NVS_TYPE_BLOB) nvs_get_blob(h, info.key, NULL, &len);
            else if (open && info.type == NVS_TYPE_STR) nvs_get_str(h, info.key, NULL, &len);
            // log-ok: test build; the NVS type byte and the entry's (keyed) name, no value
            ESP_LOGI(TAG, "TEST ls nvs %s/%s type 0x%02x %u bytes", ns_list[k], info.key, info.type,
                     (unsigned)len);
            n++;
            total += len;
            err = nvs_entry_next(&it);
        }
        nvs_release_iterator(it);
        if (open) nvs_close(h);
        ESP_LOGI(TAG, "TEST ls nvs %s: %d entries, %u bytes", ns_list[k], n, (unsigned)total);
    }
    static const char *const dirs[] = { SG_PROFILE_DATA_DIR, "/sdcard/simplego/msgs" };
    for (int k = 0; smp_storage_sd_available() && k < 2; k++) {
        if (!sg_platform_storage_lock(3000)) break;
        DIR *d = opendir(dirs[k]);
        int n = 0;
        struct dirent *de;
        while (d && (de = readdir(d))) {
            char path[300];
            struct stat st;
            snprintf(path, sizeof(path), "%s/%s", dirs[k], de->d_name);
            long size = stat(path, &st) == 0 ? (long)st.st_size : -1;
            // log-ok: test build; a keyed 8.3 file name and its size, no content
            ESP_LOGI(TAG, "TEST ls sd %s/%s %ld bytes", dirs[k], de->d_name, size);
            n++;
        }
        if (d) closedir(d);
        sg_platform_storage_unlock();
        ESP_LOGI(TAG, "TEST ls sd %s: %d files%s", dirs[k], n, d ? "" : " (no directory)");
    }
    ESP_LOGI(TAG, "TEST ls key store: %s, %u bytes, lock %s", s_part ? "partition" : "NVS",
             (unsigned)sizeof(ks_frame_t), (s_ks.flags & KS_FLAG_CALC) ? "calculator" : (s_ks.flags & KS_FLAG_PIN) ? "PIN" : "none");
}

/* "ks sdclear": every file in the profiles' data directory removed (a
 * migration replay from an NVS dump starts without them) */
static void test_sdclear(void)
{
    if (!smp_storage_sd_available() || !sg_platform_storage_lock(3000)) return;
    DIR *d = opendir(SG_PROFILE_DATA_DIR);
    int n = 0;
    struct dirent *de;
    while (d && (de = readdir(d))) {
        char path[300];
        snprintf(path, sizeof(path), "%s/%s", SG_PROFILE_DATA_DIR, de->d_name);
        if (remove(path) == 0) n++;
    }
    if (d) closedir(d);
    sg_platform_storage_unlock();
    ESP_LOGW(TAG, "TEST sdclear: %d file(s) removed", n);
}

static int cmp_i64(const void *a, const void *b)
{
    int64_t x = *(const int64_t *)a, y = *(const int64_t *)b;
    return (x > y) - (x < y);
}

/* "ks time N CALC": the unlock check N times (no profile is opened) */
static void test_time(int runs, const char *calc)
{
    if (runs < 1 || runs > 200 || !s_ks_valid) return;
    int64_t *us = malloc(sizeof(int64_t) * runs);
    if (!us) return;
    int opened = 0;
    for (int i = 0; i < runs; i++) {
        int hit;
        uint8_t pmk[32], f;
        if (try_all(sg_profile_lock_kind(), calc, &hit, pmk, &f, NULL) != 0) break;
        sodium_memzero(pmk, sizeof(pmk));
        us[i] = s_last_check_us;
        if (hit >= 0) opened++;
        vTaskDelay(1);
    }
    qsort(us, runs, sizeof(int64_t), cmp_i64);
    int64_t sum = 0;
    for (int i = 0; i < runs; i++) sum += us[i];
    ESP_LOGW(TAG, "TEST time %d runs (%s): median %lld us, mean %lld us, min %lld us, max %lld us",
             runs, opened ? "an entry opened" : "no entry opened", us[runs / 2], sum / runs, us[0],
             us[runs - 1]);
    free(us);
}

/* "ks bench OPS MEMKIB": Argon2id with these costs, three runs */
static void test_bench(unsigned ops, unsigned mem_kib)
{
    uint8_t x[32];
    for (int i = 0; i < 3; i++) {
        int64_t t0 = esp_timer_get_time();
        int rc = crypto_pwhash(x, 32, "1234+5678", 9, s_ks.common_salt, ops, (size_t)mem_kib * 1024,
                               crypto_pwhash_ALG_ARGON2ID13);
        ESP_LOGW(TAG, "TEST bench Argon2id ops %u mem %u KiB: %s %lld ms, internal free %u KB",
                 ops, mem_kib, rc == 0 ? "ok" : "FAILED", (esp_timer_get_time() - t0) / 1000,
                 (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024));
        vTaskDelay(1);
    }
    sodium_memzero(x, sizeof(x));
}

typedef struct {
    intptr_t start[24], end[24];
    int n;
} heaps_t;

static bool heap_cb(walker_heap_into_t hi, walker_block_info_t bi, void *user)
{
    (void)bi;
    heaps_t *h = user;
    if (h->n > 0 && h->start[h->n - 1] == hi.start) return true;
    if (h->n < 24) {
        h->start[h->n] = hi.start;
        h->end[h->n] = hi.end;
        h->n++;
    }
    return true;
}

static int scan(const uint8_t *a, const uint8_t *b, const uint8_t *pat)
{
    int hits = 0;
    uint8_t first = pat[0];
    for (const uint8_t *p = a; p + 32 <= b; p++) {
        if (*p == first && memcmp(p, pat, 32) == 0) hits++;
    }
    return hits;
}

/* "ks scan": the last opened master key and its record key anywhere in
 * RAM (every heap, used and free, task stacks with them, and the static
 * data) */
static void test_scan(void)
{
    if (s_test_pmk_magic != TEST_PMK_MAGIC) {
        ESP_LOGW(TAG, "TEST scan: no master key kept (open a profile first)");
        return;
    }
    extern int _data_start, _data_end, _bss_start, _bss_end;
    static heaps_t h;
    memset(&h, 0, sizeof(h));
    heap_caps_walk_all(heap_cb, &h);
    int hits_int = 0, hits_ext = 0;
    size_t bytes = 0;
    int64_t t0 = esp_timer_get_time();
    for (int i = 0; i < h.n; i++) {
        int n = scan((const uint8_t *)h.start[i], (const uint8_t *)h.end[i], s_test_pmk_copy);
        if (esp_ptr_external_ram((void *)h.start[i])) hits_ext += n;
        else hits_int += n;
        bytes += h.end[i] - h.start[i];
    }
    int hits_static = scan((const uint8_t *)&_data_start, (const uint8_t *)&_data_end, s_test_pmk_copy) +
                      scan((const uint8_t *)&_bss_start, (const uint8_t *)&_bss_end, s_test_pmk_copy);
    int rec = scan((const uint8_t *)&_data_start, (const uint8_t *)&_data_end, s_test_krec_copy) +
              scan((const uint8_t *)&_bss_start, (const uint8_t *)&_bss_end, s_test_krec_copy);
    for (int i = 0; i < h.n; i++) rec += scan((const uint8_t *)h.start[i], (const uint8_t *)h.end[i], s_test_krec_copy);
    int st = scan((const uint8_t *)&_data_start, (const uint8_t *)&_data_end, s_test_kstore_copy) +
             scan((const uint8_t *)&_bss_start, (const uint8_t *)&_bss_end, s_test_kstore_copy);
    for (int i = 0; i < h.n; i++) st += scan((const uint8_t *)h.start[i], (const uint8_t *)h.end[i], s_test_kstore_copy);
    ESP_LOGW(TAG, "TEST scan: master key found %d times (internal heaps %d, PSRAM %d, static %d), "
             "record key %d times, file store key %d times; %d heaps, %u KB, %lld ms; profile %s",
             hits_int + hits_ext + hits_static, hits_int, hits_ext, hits_static, rec, st, h.n,
             (unsigned)(bytes / 1024), (esp_timer_get_time() - t0) / 1000, s_open ? "open" : "closed");
}

bool sg_profile_test_line(const char *line)
{
    if (strcmp(line, "ks ls") == 0) {
        test_ls();
        return true;
    }
    if (strcmp(line, "ks scan") == 0) {
        test_scan();
        return true;
    }
    if (strcmp(line, "ks sdclear") == 0) {
        test_sdclear();
        return true;
    }
    if (strcmp(line, "ks forget") == 0) {
        sodium_memzero(s_test_pmk_copy, sizeof(s_test_pmk_copy));
        sodium_memzero(s_test_krec_copy, sizeof(s_test_krec_copy));
        sodium_memzero(s_test_kstore_copy, sizeof(s_test_kstore_copy));
        s_test_pmk_magic = 0;
        return true;
    }
    if (strncmp(line, "ks time ", 8) == 0) {
        char *end = NULL;
        long runs = strtol(line + 8, &end, 10);
        if (end && *end == ' ' && sg_profile_candidate(end + 1)) test_time((int)runs, end + 1);
        return true;
    }
    if (strncmp(line, "ks bench ", 9) == 0) {
        unsigned ops = 0, mem = 0;
        if (sscanf(line + 9, "%u %u", &ops, &mem) == 2 && ops >= 1 && mem >= 8) test_bench(ops, mem);
        return true;
    }
    return false;
}
#else
void sg_profile_test_keep(void) {}
bool sg_profile_test_line(const char *line) { (void)line; return false; }
#endif
