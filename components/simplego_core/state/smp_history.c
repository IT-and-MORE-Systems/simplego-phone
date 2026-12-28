/**
 * SimpleGo - smp_history.c
 * Encrypted Chat History on SD Card
 *
 * Architecture:
 *   - Master key "hist_mk": a record of the open profile (Phone 15)
 *   - AES-256-GCM per-message encryption, one file per contact: a 32-byte
 *     header and the records behind it (smp_history.h)
 *   - SD access serialised through the storage lock
 *
 * Record formats (see smp_history.h):
 *   v3 (written since Phone 02a): key per contact from HKDF(hist_mk, contact
 *       salt, device MAC); fresh random 96-bit nonce per record, stored with
 *       the record; record index bound as AAD.
 *   legacy (read only): key per slot from HKDF(hist_mk, "simplego-history",
 *       slot + MAC); nonce derived from slot and record index. Never written
 *       again: a new contact in a reused slot would get the same key and the
 *       same nonces as the previous contact.
 *
 * The contact salt is a random 16-byte value kept in NVS key "hs_XX". It is
 * created when a contact is created, deleted together with the contact,
 * and copied into the file header so a file left over from a former
 * contact in the same slot is detected.
 *
 * A power cut (Phone 38) can come at every write:
 *   - The records count, the number in the header is a hint. At the first
 *     use of a chat after a start its records are walked (slot_look): a
 *     wrong number, half a record at the end and an empty file are put
 *     right, also the record numbers that a cut of an older firmware
 *     shifted. What cannot be read any more is set aside (".old"), and a
 *     line in the chat says so.
 *   - A new message is on the card before the header counts it.
 *   - A change is first written as a whole to another place: the sealed
 *     record "hr_XX" (redo_t) with the new bytes, or, when they are many,
 *     the file ".jnl" with its key in that record. That record is one
 *     write. From then on the change is made, whenever the power goes:
 *     slot_look writes it into the file again. A message that got shorter
 *     keeps its length (padding); one that got longer moves what is behind
 *     it.
 *   - Nothing is renamed (sg_cardfile.h).
 *
 * All functions except smp_history_contact_created() MUST be called from
 * the App Task (Internal SRAM stack) because NVS writes crash with a PSRAM
 * stack (SPI flash cache conflict). smp_history_get_counts() and
 * smp_history_delete() are also used from the LVGL task.
 *
 * Session 37 - Auftrag von Prinzessin Mausi
 * Session 37b - SD Mutex + DMA hint (Mausi Architektur-Entscheidung)
 * SPDX-License-Identifier: AGPL-3.0
 */

#include "smp_history.h"
#include "smp_timed.h"
#include "smp_storage.h"       // NVS blobs, smp_storage_sd_available()
#include "sg_cardfile.h"       // Phone 38: files that survive a power cut
#include "sg_profile_keys.h"   // Phone 15: keyed file names of the open profile
#include "sg_entropy.h"        // salts and nonces from the fail-closed entropy pool
#include "esp_log.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "sg_crypto.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "core_platform.h"      // storage bus lock (a shared bus: a mutex, Session 37b)
#include "esp_heap_caps.h"     // Session 40a: PSRAM allocation for raw record buffer
#include "esp_timer.h"
#include "esp_mac.h"           // SEC-05: Device-bound HKDF via chip MAC
#include "sodium.h"            // sodium_memzero
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>
#include <sys/stat.h>
#include "smp_tasks.h"      // Phone 18s: sg_timed_boot_run
#include "sg_stamp.h"       // Phone 38b: times before the clock was set

static const char *TAG = "HISTORY";

static uint8_t s_master_key[HISTORY_MASTER_KEY_LEN];
static bool s_initialized = false;

/* Slots whose contact was created but whose history salt is not yet
 * written (set from the Network Task, handled on the App Task). */
static volatile uint8_t s_new_contact[HISTORY_MAX_SLOTS];

_Static_assert(sizeof(history_header_t) == HISTORY_HEADER_SIZE,
               "history_header_t must stay 32 bytes");
_Static_assert(HISTORY_RELAY_ID_MAX == sizeof(((history_message_t *)0)->relay_id), "relay id");

/* Record sizes */
#define LEGACY_REC_OVERHEAD  (2 + HISTORY_GCM_IV_LEN + HISTORY_GCM_TAG_LEN)
#define V3_REC_OVERHEAD      (2 + 1 + HISTORY_GCM_IV_LEN + HISTORY_GCM_TAG_LEN)
#define V2_PT_HEADER         12   /* direction + status + timestamp(8) + len(2) */
#define V1_PT_HEADER         11   /* direction + timestamp(8) + len(2) */
#define HISTORY_AAD_LEN      5    /* format byte + record index (uint32 BE) */
/* the longest record an older firmware reads: padding never makes one longer */
#define REC_OLD_MAX          (V3_REC_OVERHEAD + V2_PT_HEADER + HISTORY_MAX_PAYLOAD)
#define REC_MAX              (REC_OLD_MAX + 512)
/* Phone 38: a new record's plaintext has room for a few reactions and is a
 * whole number of PAD_STEP bytes, so most changes keep its length */
#define PAD_ROOM             20
#define PAD_STEP             32

/* What is known of a chat's file since the start (PSRAM, made when used) */
#define RING 64
typedef struct {
    bool ready;                     /* its records were walked (slot_look) */
    uint32_t n;                     /* records in it */
    uint32_t end;                   /* the byte after the last one; 0: no file */
    uint32_t cnt;                   /* offsets kept: of the records n - cnt to n - 1 */
    uint32_t off[RING];
    /* the relay's message the newest received record came in */
    bool rx_known;
    uint8_t rx_len;
    uint8_t rx_id[HISTORY_RELAY_ID_MAX];
    uint16_t rx_no;
} hist_slot_t;
static hist_slot_t *s_slot[HISTORY_MAX_SLOTS];
static bool s_card_went;        /* in this run: the card in the device may be another one (Phone 38) */

/* A chat that is being cleared: nothing goes in or out until it is */
static bool s_on_hold[HISTORY_MAX_SLOTS];

/* The chat whose file fails again and again while there is a card. After
 * BAD_TRIES over BAD_MS its file is moved to other clusters (rescue) */
#define BAD_TRIES 4
#define BAD_MS    60000
#define BAD_FORGET_MS 1800000
#define BAD_SLOTS 4
static struct {
    uint8_t slot, tries;            /* tries 0: free */
    uint8_t moved;                  /* how often it was moved already: the pause doubles */
    int64_t since_ms;
} s_bad[BAD_SLOTS];
_Static_assert(RING >= HISTORY_MAX_LOAD, "what is loaded has its offsets");

/* Timeout for the storage lock: generous for a slow card */
#define SPI2_BUS_TIMEOUT_MS  3000

static inline bool sd_lock(void)
{
    return sg_platform_storage_lock(SPI2_BUS_TIMEOUT_MS);
}

static inline void sd_unlock(void)
{
    sg_platform_storage_unlock();
}

/* ============================================================
 * Paths and NVS keys
 * ============================================================ */
/* Phone 15: the files of every profile share SG_PROFILE_DATA_DIR under
 * names keyed by the open profile (docs/security/profiles-and-keys.md, 7);
 * the logical names are the old ones. */
#define PATH_LEN 64
static void hist_path(uint8_t slot, const char *ext, char path[PATH_LEN])
{
    char logical[16], n83[13];
    snprintf(logical, sizeof(logical), "chat_%02X.%s", slot, ext);
    if (!sg_profile_file_name(logical, n83)) {
        snprintf(n83, sizeof(n83), "none.%s", ext);   /* no profile: nothing opens */
    }
    snprintf(path, PATH_LEN, "%s/%s", SG_PROFILE_DATA_DIR, n83);
}

static void history_salt_key(uint8_t slot, char *key, size_t key_len)
{
    snprintf(key, key_len, "hs_%02x", slot);
}

static void redo_key(uint8_t slot, char *key, size_t key_len)
{
    snprintf(key, key_len, "hr_%02x", slot);
}

static bool header_magic_ok(const history_header_t *h)
{
    return h->magic[0] == HISTORY_MAGIC_0 && h->magic[1] == HISTORY_MAGIC_1 &&
           h->magic[2] == HISTORY_MAGIC_2 && h->magic[3] == HISTORY_MAGIC_3;
}

/* ============================================================
 * Key derivation
 *
 * SEC-05: The chip's unique MAC address binds derived keys to this
 * specific device. Same master key on a different ESP32-S3 produces
 * completely different keys.
 * ============================================================ */
static esp_err_t history_hkdf(const uint8_t *salt, size_t salt_len,
                              const char *info, size_t info_len,
                              uint8_t *out_key)
{
    int ret = sg_hkdf_sha256(salt, salt_len,
                             s_master_key, HISTORY_MASTER_KEY_LEN,
                             (const uint8_t *)info, info_len,
                             out_key, HISTORY_MASTER_KEY_LEN);
    if (ret != 0) {
        ESP_LOGE(TAG, "HKDF failed");
        sodium_memzero(out_key, HISTORY_MASTER_KEY_LEN);
        return ESP_FAIL;
    }
    return ESP_OK;
}

/* Legacy key (read only): salt "simplego-history", info slot + MAC. */
static esp_err_t history_derive_legacy_key(uint8_t slot, uint8_t *out_key)
{
    static const uint8_t salt[] = "simplego-history";
    uint8_t mac[6];
    esp_efuse_mac_get_default(mac);

    char info[48];
    int info_len = snprintf(info, sizeof(info),
                            "simplego-slot-%02x-%02x%02x%02x%02x%02x%02x",
                            slot, mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    return history_hkdf(salt, sizeof(salt) - 1, info, (size_t)info_len, out_key);
}

/* v3 key: salt = contact salt, info = format label + MAC. */
static esp_err_t history_derive_v3_key(const uint8_t *contact_salt, uint8_t *out_key)
{
    uint8_t mac[6];
    esp_efuse_mac_get_default(mac);

    char info[48];
    int info_len = snprintf(info, sizeof(info),
                            "simplego-hist-v3-%02x%02x%02x%02x%02x%02x",
                            mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    return history_hkdf(contact_salt, HISTORY_SALT_LEN, info, (size_t)info_len, out_key);
}

/* Legacy nonce (read only): slot + record index. */
static void history_build_legacy_nonce(uint8_t slot, uint32_t msg_index, uint8_t *iv)
{
    memset(iv, 0, HISTORY_GCM_IV_LEN);
    iv[0] = 0x00;
    iv[1] = slot;
    iv[8]  = (uint8_t)((msg_index >> 24) & 0xFF);
    iv[9]  = (uint8_t)((msg_index >> 16) & 0xFF);
    iv[10] = (uint8_t)((msg_index >> 8) & 0xFF);
    iv[11] = (uint8_t)(msg_index & 0xFF);
}

/* v3 AAD: format byte + record index, so records cannot be reordered. */
static void history_build_aad(uint32_t msg_index, uint8_t *aad)
{
    aad[0] = HISTORY_REC_FMT_V3;
    aad[1] = (uint8_t)((msg_index >> 24) & 0xFF);
    aad[2] = (uint8_t)((msg_index >> 16) & 0xFF);
    aad[3] = (uint8_t)((msg_index >> 8) & 0xFF);
    aad[4] = (uint8_t)(msg_index & 0xFF);
}

/* ============================================================
 * Contact salt
 * ============================================================ */

/* Phone 38: a slot whose salt is not in the key store, while its file is on
 * the card: the file's header holds the salt, too, and a record that opens
 * with it proves it. 1: found, 0: there is none, -1: the card did not say. */
static int salt_from_file(uint8_t slot, uint8_t *salt);

/* Load the contact salt of a slot. With create=true a missing salt is
 * generated and stored (contacts that existed before format v3). */
static esp_err_t history_get_salt(uint8_t slot, uint8_t *salt, bool create)
{
    char key[16];
    history_salt_key(slot, key, sizeof(key));

    size_t len = 0;
    esp_err_t err = smp_storage_load_blob(key, salt, HISTORY_SALT_LEN, &len);
    if (err == ESP_OK && len == HISTORY_SALT_LEN) {
        return ESP_OK;
    }
    if (err == ESP_OK) {
        ESP_LOGE(TAG, "Salt for slot %u has wrong size %u", slot, (unsigned)len);
        sodium_memzero(salt, HISTORY_SALT_LEN);
        return ESP_ERR_INVALID_SIZE;
    }
    if (err != ESP_ERR_NVS_NOT_FOUND && !smp_storage_gone(key)) return err;
    /* NVS says "not found" also for an entry it dropped as damaged: a new
     * salt would make the chat one of a former contact, and it would go */
    int there = salt_from_file(slot, salt);
    if (there < 0) return ESP_FAIL;
    if (there > 0) {
        ESP_LOGW(TAG, "Slot %u: its salt was lost and came back from the chat's file", slot);
        smp_storage_save_blob_sync(key, salt, HISTORY_SALT_LEN);
        return ESP_OK;
    }
    if (!create) return ESP_ERR_NVS_NOT_FOUND;

    if (sg_entropy_fill(salt, HISTORY_SALT_LEN) != SG_ENTROPY_OK) {
        ESP_LOGE(TAG, "no random bytes: salt for slot %u not created", slot);
        return ESP_FAIL;
    }
    err = smp_storage_save_blob_sync(key, salt, HISTORY_SALT_LEN);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Salt for slot %u not stored: %s", slot, esp_err_to_name(err));
        sodium_memzero(salt, HISTORY_SALT_LEN);
        return err;
    }
    ESP_LOGI(TAG, "History salt created for slot %u", slot);
    return ESP_OK;
}

/* Every file of the slot and what waits to be written into them: gone, and
 * unreadable from the first write on (the salt in the header's sector is
 * nowhere else once the record "hs_XX" is gone or another). Caller holds
 * the SD lock. */
static bool legacy_rewrite(uint8_t slot);
static bool history_files_gone(uint8_t slot)
{
    static const char *const ext[] = { "tmp", "old", "jnl", "spr", "bin" };
    /* a sector that cannot be overwritten must not keep the file for ever:
     * at the third try its name goes without that */
    static uint8_t failed[HISTORY_MAX_SLOTS];
    bool force = failed[slot] >= 2 && smp_storage_sd_available();
    char path[PATH_LEN], key[16];
    bool ok = legacy_rewrite(slot) || force;    /* no two names on the same clusters */
    for (size_t i = 0; i < sizeof(ext) / sizeof(ext[0]); i++) {
        hist_path(slot, ext[i], path);
        if (sg_cardfile_destroy(path)) continue;
        if (force) remove(path);
        if (!force || sg_cardfile_is(path, NULL) != 0) ok = false;
    }
    if (ok) failed[slot] = 0;
    else if (failed[slot] < 2) failed[slot]++;
    redo_key(slot, key, sizeof(key));
    if (smp_storage_exists(key) && smp_storage_delete(key) != ESP_OK) ok = false;
    snprintf(key, sizeof(key), "hp_%02x", slot);        /* park_key */
    if (smp_storage_exists(key) && smp_storage_delete(key) != ESP_OK) ok = false;
    if (s_slot[slot]) memset(s_slot[slot], 0, sizeof(*s_slot[slot]));
    return ok;
}

/* A contact was created in this slot: give it a fresh salt and remove any
 * file a former contact left behind. App Task only. */
static void history_apply_new_contact(uint8_t slot)
{
    if (slot >= HISTORY_MAX_SLOTS || !s_new_contact[slot]) return;
    s_new_contact[slot] = 0;

    char key[16];
    history_salt_key(slot, key, sizeof(key));

    if (smp_storage_sd_available() && sd_lock()) {
        char path[PATH_LEN];
        hist_path(slot, "bin", path);
        if (sg_cardfile_is(path, NULL) != 0) {
            ESP_LOGW(TAG, "Slot %u: history file of a former contact removed", slot);
            history_files_gone(slot);
        }
        sd_unlock();
    }

    uint8_t salt[HISTORY_SALT_LEN];
    if (sg_entropy_fill(salt, sizeof(salt)) != SG_ENTROPY_OK) {
        /* No salt stored: remove a stale one so it is never reused for
         * the new contact (the first append then tries again). */
        smp_storage_delete(key);
        s_new_contact[slot] = 1;
        ESP_LOGE(TAG, "no random bytes: salt for new contact in slot %u not created", slot);
        return;
    }
    if (s_slot[slot]) memset(s_slot[slot], 0, sizeof(*s_slot[slot]));
    esp_err_t err = smp_storage_save_blob_sync(key, salt, sizeof(salt));
    sodium_memzero(salt, sizeof(salt));
    if (err != ESP_OK) {
        /* Without a stored salt the first append creates one. Remove a
         * stale salt so it is never reused for the new contact. */
        smp_storage_delete(key);
        s_new_contact[slot] = 1;
        ESP_LOGE(TAG, "Salt for new contact in slot %u not stored: %s",
                 slot, esp_err_to_name(err));
        return;
    }
    ESP_LOGI(TAG, "History salt created for new contact in slot %u", slot);
}

void smp_history_contact_created(uint8_t slot)
{
    if (slot < HISTORY_MAX_SLOTS) {
        s_new_contact[slot] = 1;
    }
}

void smp_history_process_pending(void)
{
    if (!s_initialized) return;
    for (int i = 0; i < HISTORY_MAX_SLOTS; i++) {
        if (s_new_contact[i]) {
            history_apply_new_contact((uint8_t)i);
        }
    }
}

/* ============================================================
 * Record payload: v2 layout plus the optional extension
 * ============================================================ */
#define HISTORY_EXT_TAG 'E'
/* Phone 18s, after the 'E' block: 'T' ttl (u32 BE) delete_at (i64 BE) */
#define HISTORY_TIMED_TAG 'T'
#define HISTORY_TIMED_LEN 13
/* Phone 23b, after the 'E' block and 'T' (each only when set; older
 * firmware stops reading at the first it does not know):
 *   'Q' dir(1) id_len(1) quote_id text_len(1) quote_text   a reply's quote
 *   'R' len(1) own_reactions                               the device's reactions
 * Phone 38, after those:
 *   'I' len(1) relay_id no(u16 BE)   the relay's message it came in
 *   'U' 4 start(u32 BE)              Phone 38b: written while the clock was not
 *                                    set, timestamp counts from that start
 *   'P' zeros to the end             room for changes, always the last */
#define HISTORY_QUOTE_TAG 'Q'
#define HISTORY_OWN_TAG   'R'
#define HISTORY_RELAY_TAG 'I'
#define HISTORY_CLOCK_TAG 'U'
#define HISTORY_PAD_TAG   'P'

static bool history_has_timed(const history_message_t *m)
{
    return m->ttl > 0;
}

static bool history_has_quote(const history_message_t *m)
{
    return m->quote_id[0] != '\0';
}

static bool history_has_ext(const history_message_t *m)
{
    return m->flags != 0 || m->msg_id[0] != '\0' || m->reactions[0] != '\0' || history_has_timed(m) ||
           history_has_quote(m) || m->own_reactions[0] != '\0' || m->relay_id_len != 0 || m->clock_start != 0;
}

/* The length a plaintext of len bytes is written with: old_len for a
 * changed record (0: a new one) when it fits, so the record keeps its
 * place, else with room for the next changes */
static size_t padded_len(size_t len, size_t old_len)
{
    if (old_len && len <= old_len) return old_len;
    const size_t top = REC_OLD_MAX - V3_REC_OVERHEAD;
    size_t want = (len + PAD_ROOM + PAD_STEP - 1) / PAD_STEP * PAD_STEP;
    return want <= top ? want : len < top ? top : len;
}

/* Plaintext of one record into a new buffer (caller wipes and frees).
 * old_len: what the record's plaintext has now, 0 for a new record. */
static uint8_t *history_pack(const history_message_t *m, size_t old_len, size_t *out_len)
{
    uint16_t text_len = m->text_len;
    if (text_len > HISTORY_MAX_TEXT) text_len = HISTORY_MAX_TEXT;
    size_t id_len = strnlen(m->msg_id, HISTORY_MSG_ID_MAX - 1);
    size_t re_len = strnlen(m->reactions, HISTORY_REACT_MAX - 1);
    size_t ext_len = history_has_ext(m) ? 4 + id_len + re_len : 0;
    if (history_has_timed(m)) ext_len += HISTORY_TIMED_LEN;
    size_t qid_len = strnlen(m->quote_id, HISTORY_MSG_ID_MAX - 1);
    size_t qt_len = strnlen(m->quote_text, HISTORY_QUOTE_MAX - 1);
    size_t own_len = strnlen(m->own_reactions, HISTORY_REACT_MAX - 1);
    if (history_has_quote(m)) ext_len += 4 + qid_len + qt_len;
    if (own_len) ext_len += 2 + own_len;
    uint8_t rl = m->relay_id_len <= HISTORY_RELAY_ID_MAX ? m->relay_id_len : 0;
    if (rl) ext_len += 2u + rl + 2u;
    if (m->clock_start) ext_len += 6;
    size_t len = padded_len(V2_PT_HEADER + text_len + ext_len, old_len);

    uint8_t *pt = calloc(1, len);
    if (!pt) return NULL;
    size_t o = 0;
    pt[o++] = m->direction;
    pt[o++] = m->delivery_status;
    for (int i = 7; i >= 0; i--) pt[o++] = (uint8_t)((m->timestamp >> (i * 8)) & 0xFF);
    pt[o++] = (uint8_t)((text_len >> 8) & 0xFF);
    pt[o++] = (uint8_t)(text_len & 0xFF);
    memcpy(&pt[o], m->text, text_len);
    o += text_len;
    if (ext_len) {
        pt[o++] = HISTORY_EXT_TAG;
        pt[o++] = m->flags;
        pt[o++] = (uint8_t)id_len;
        memcpy(&pt[o], m->msg_id, id_len);
        o += id_len;
        pt[o++] = (uint8_t)re_len;
        memcpy(&pt[o], m->reactions, re_len);
        o += re_len;
        if (history_has_timed(m)) {
            pt[o++] = HISTORY_TIMED_TAG;
            for (int i = 3; i >= 0; i--) pt[o++] = (uint8_t)(((uint32_t)m->ttl >> (i * 8)) & 0xFF);
            for (int i = 7; i >= 0; i--) pt[o++] = (uint8_t)(((uint64_t)m->delete_at >> (i * 8)) & 0xFF);
        }
        if (history_has_quote(m)) {
            pt[o++] = HISTORY_QUOTE_TAG;
            pt[o++] = m->quote_dir;
            pt[o++] = (uint8_t)qid_len;
            memcpy(&pt[o], m->quote_id, qid_len);
            o += qid_len;
            pt[o++] = (uint8_t)qt_len;
            memcpy(&pt[o], m->quote_text, qt_len);
            o += qt_len;
        }
        if (own_len) {
            pt[o++] = HISTORY_OWN_TAG;
            pt[o++] = (uint8_t)own_len;
            memcpy(&pt[o], m->own_reactions, own_len);
            o += own_len;
        }
        if (rl) {
            pt[o++] = HISTORY_RELAY_TAG;
            pt[o++] = (uint8_t)(rl + 2);
            memcpy(&pt[o], m->relay_id, rl);
            o += rl;
            pt[o++] = (uint8_t)(m->relay_no >> 8);
            pt[o++] = (uint8_t)m->relay_no;
        }
        if (m->clock_start) {
            pt[o++] = HISTORY_CLOCK_TAG;
            pt[o++] = 4;
            for (int i = 3; i >= 0; i--) pt[o++] = (uint8_t)(m->clock_start >> (i * 8));
        }
    }
    if (o < len) pt[o] = HISTORY_PAD_TAG;       /* zeros follow */
    *out_len = len;
    return pt;
}

/* Parse one record's plaintext. has_status: v3 records and v2 files carry
 * delivery_status, v1 files do not. Returns false if too short. */
static bool history_unpack(const uint8_t *pt, size_t pt_len, bool has_status,
                           history_message_t *m)
{
    size_t hdr = has_status ? V2_PT_HEADER : V1_PT_HEADER;
    if (pt_len < hdr) return false;
    memset(m, 0, offsetof(history_message_t, text));
    m->text[0] = '\0';

    size_t p = 0;
    m->direction = pt[p++];
    m->delivery_status = has_status ? pt[p++] : 0;
    m->timestamp = 0;
    for (int b = 7; b >= 0; b--) m->timestamp |= ((int64_t)pt[p++]) << (b * 8);

    /* Full text kept (up to HISTORY_MAX_TEXT); UI truncates later */
    uint16_t stored = ((uint16_t)pt[p] << 8) | pt[p + 1];
    p += 2;
    if (stored > pt_len - p) stored = (uint16_t)(pt_len - p);
    uint16_t copy = stored > HISTORY_MAX_TEXT - 1 ? HISTORY_MAX_TEXT - 1 : stored;
    memcpy(m->text, &pt[p], copy);
    m->text[copy] = '\0';
    m->text_len = copy;
    p += stored;

    /* Extension (Phone 07): flags, chat message id, reactions */
    if (p + 4 <= pt_len && pt[p] == HISTORY_EXT_TAG) {
        size_t q = p + 1;
        uint8_t flags = pt[q++];
        uint8_t id_len = pt[q++];
        if (id_len < HISTORY_MSG_ID_MAX && q + id_len + 1 <= pt_len) {
            memcpy(m->msg_id, &pt[q], id_len);
            m->msg_id[id_len] = '\0';
            q += id_len;
            uint8_t re_len = pt[q++];
            if (re_len < HISTORY_REACT_MAX && q + re_len <= pt_len) {
                memcpy(m->reactions, &pt[q], re_len);
                m->reactions[re_len] = '\0';
                q += re_len;
                /* Phone 18s: a disappearing message's ttl and time */
                if (q + HISTORY_TIMED_LEN <= pt_len && pt[q] == HISTORY_TIMED_TAG) {
                    uint32_t t = 0;
                    uint64_t d = 0;
                    for (int b = 1; b <= 4; b++) t = (t << 8) | pt[q + b];
                    for (int b = 5; b <= 12; b++) d = (d << 8) | pt[q + b];
                    if (t > 0 && t < 0x80000000u) {
                        m->ttl = (int32_t)t;
                        m->delete_at = (int64_t)d;
                    }
                    q += HISTORY_TIMED_LEN;
                }
                /* Phone 23b: a reply's quote */
                if (q + 4 <= pt_len && pt[q] == HISTORY_QUOTE_TAG) {
                    uint8_t dir = pt[q + 1], il = pt[q + 2];
                    size_t at = q + 3;
                    if (il > 0 && il < HISTORY_MSG_ID_MAX && at + il + 1 <= pt_len) {
                        uint8_t tl = pt[at + il];
                        if (tl < HISTORY_QUOTE_MAX && at + il + 1 + tl <= pt_len) {
                            memcpy(m->quote_id, &pt[at], il);
                            m->quote_id[il] = '\0';
                            m->quote_dir = dir == HISTORY_DIR_SENT ? HISTORY_DIR_SENT : HISTORY_DIR_RECEIVED;
                            memcpy(m->quote_text, &pt[at + il + 1], tl);
                            m->quote_text[tl] = '\0';
                            q = at + il + 1 + tl;
                        }
                    }
                }
                /* Phone 23b: the device's own reactions */
                if (q + 2 <= pt_len && pt[q] == HISTORY_OWN_TAG) {
                    uint8_t ol = pt[q + 1];
                    if (ol < HISTORY_REACT_MAX && q + 2 + ol <= pt_len) {
                        memcpy(m->own_reactions, &pt[q + 2], ol);
                        m->own_reactions[ol] = '\0';
                        q += 2u + ol;
                    }
                }
                /* Phone 38: the relay's message it came in */
                if (q + 2 <= pt_len && pt[q] == HISTORY_RELAY_TAG) {
                    uint8_t l = pt[q + 1];
                    if (l > 2 && l - 2 <= HISTORY_RELAY_ID_MAX && q + 2 + l <= pt_len) {
                        m->relay_id_len = (uint8_t)(l - 2);
                        memcpy(m->relay_id, &pt[q + 2], m->relay_id_len);
                        m->relay_no = (uint16_t)((pt[q + l] << 8) | pt[q + l + 1]);
                        q += 2u + l;
                    }
                }
                /* Phone 38b: written while the clock was not set */
                if (q + 6 <= pt_len && pt[q] == HISTORY_CLOCK_TAG && pt[q + 1] == 4) {
                    for (int b = 2; b <= 5; b++) m->clock_start = (m->clock_start << 8) | pt[q + b];
                }
            }
            m->flags = flags;
        }
    }
    return true;
}

/* Encrypt a plaintext as v3 record number msg_index. Returns the whole
 * record (record_len first) in a new buffer, or NULL. */
static uint8_t *history_seal(const uint8_t *key, uint32_t msg_index,
                             const uint8_t *pt, size_t pt_len, size_t *rec_len_out)
{
    size_t rec_len = V3_REC_OVERHEAD + pt_len;
    if (rec_len > 0xFFFF) return NULL;
    uint8_t *rec = malloc(rec_len);
    if (!rec) return NULL;

    rec[0] = (uint8_t)((rec_len >> 8) & 0xFF);
    rec[1] = (uint8_t)(rec_len & 0xFF);
    rec[2] = HISTORY_REC_FMT_V3;
    uint8_t *iv = &rec[3];
    uint8_t *ct = &rec[3 + HISTORY_GCM_IV_LEN];
    uint8_t *tag = ct + pt_len;
    if (sg_entropy_fill(iv, HISTORY_GCM_IV_LEN) != SG_ENTROPY_OK) {
        ESP_LOGE(TAG, "no random bytes: GCM encrypt aborted");
        free(rec);
        return NULL;
    }

    uint8_t aad[HISTORY_AAD_LEN];
    history_build_aad(msg_index, aad);

    int ret = sg_aes256gcm_encrypt(key, iv, HISTORY_GCM_IV_LEN, aad, HISTORY_AAD_LEN,
                                   pt, pt_len, ct, tag);
    if (ret != 0) {
        ESP_LOGE(TAG, "GCM encrypt failed");
        free(rec);
        return NULL;
    }
    *rec_len_out = rec_len;
    return rec;
}

/* ============================================================
 * Init: Load or generate master key from NVS
 * ============================================================ */

/* Phone 38: the master key is stored twice. If both are gone although this
 * profile has contacts, it may be back at the next start: this one goes on
 * without the chats (the relays keep the messages). Only a second start that
 * does not find it either makes a new one. */
#define MISSING_KEY "hist_miss"
static bool may_make_key(void)
{
    static bool refused;
    if (refused) return false;
    if (sg_contact_count() == 0) return true;
    uint8_t v = 0;
    size_t n = 0;
    if (smp_storage_load_blob(MISSING_KEY, &v, 1, &n) == ESP_OK && n == 1 && v == 1) return true;
    v = 1;
    smp_storage_save_blob_sync(MISSING_KEY, &v, 1);
    refused = true;
    return false;
}

esp_err_t smp_history_init(void)
{
    if (s_initialized) return ESP_OK;

    /* Phone 15: the master key is a record of the open profile */
    size_t key_len = 0;
    esp_err_t err = smp_storage_load_pair(HISTORY_NVS_KEY, s_master_key, HISTORY_MASTER_KEY_LEN, &key_len);

    if (err == ESP_ERR_NVS_NOT_FOUND && !may_make_key()) {
        ESP_LOGE(TAG, "the master key is gone: no chats in this run");
        return err;
    }
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        // First start: generate master key
        ESP_LOGI(TAG, "Generating new master key");
        if (sg_entropy_fill(s_master_key, HISTORY_MASTER_KEY_LEN) != SG_ENTROPY_OK) {
            ESP_LOGE(TAG, "no random bytes: master key not generated");
            sodium_memzero(s_master_key, sizeof(s_master_key));
            return ESP_FAIL;
        }
        err = smp_storage_save_pair(HISTORY_NVS_KEY, s_master_key, HISTORY_MASTER_KEY_LEN);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "NVS write master key failed: %s", esp_err_to_name(err));
            sodium_memzero(s_master_key, sizeof(s_master_key));
            return err;
        }
        ESP_LOGI(TAG, "Master key generated and persisted");
    } else if (err != ESP_OK || key_len != HISTORY_MASTER_KEY_LEN) {
        ESP_LOGE(TAG, "NVS read master key failed: %s", esp_err_to_name(err));
        sodium_memzero(s_master_key, sizeof(s_master_key));
        return err != ESP_OK ? err : ESP_ERR_INVALID_SIZE;
    } else {
        ESP_LOGI(TAG, "Master key loaded from NVS");
    }
    if (smp_storage_exists(MISSING_KEY)) smp_storage_delete(MISSING_KEY);

    // Ensure message directory exists (mutex-protected)
    sd_lock();
    mkdir("/sdcard/simplego", 0755);
    mkdir(SG_PROFILE_DATA_DIR, 0755);
    /* history files of an older firmware get their keyed names (once) */
    sg_profile_migrate_history_files();
    sd_unlock();

    s_initialized = true;
    ESP_LOGI(TAG, "History engine initialized (AES-256-GCM, record format v3)");
    return ESP_OK;
}

/* ============================================================
 * Decrypt one record in place. Returns the plaintext pointer and length,
 * or NULL. rec points at record_len; rec_len was bounds-checked.
 * ============================================================ */
static uint8_t *history_open_record(uint8_t *rec, uint16_t rec_len, uint32_t msg_idx,
                                    uint8_t slot,
                                    const uint8_t *legacy_key, const uint8_t *v3_key,
                                    bool *is_v3, size_t *pt_len)
{
    const uint8_t *key;
    const uint8_t *iv;
    uint8_t legacy_iv[HISTORY_GCM_IV_LEN];
    uint8_t aad[HISTORY_AAD_LEN];
    const uint8_t *aad_ptr = NULL;
    size_t aad_len = 0;
    uint8_t *ct;
    size_t ct_len;

    if (rec[2] == HISTORY_REC_FMT_V3) {
        if (!v3_key || rec_len < V3_REC_OVERHEAD + V2_PT_HEADER) return NULL;
        *is_v3 = true;
        key = v3_key;
        iv = &rec[3];
        ct = &rec[3 + HISTORY_GCM_IV_LEN];
        ct_len = rec_len - V3_REC_OVERHEAD;
        history_build_aad(msg_idx, aad);
        aad_ptr = aad;
        aad_len = HISTORY_AAD_LEN;
    } else if (rec[2] == 0x00) {
        /* Legacy record: the stored nonce starts with 0x00 (slot as uint16) */
        if (!legacy_key || rec_len < LEGACY_REC_OVERHEAD + V1_PT_HEADER) return NULL;
        *is_v3 = false;
        key = legacy_key;
        history_build_legacy_nonce(slot, msg_idx, legacy_iv);
        if (memcmp(legacy_iv, &rec[2], HISTORY_GCM_IV_LEN) != 0) {
            return NULL;
        }
        iv = &rec[2];
        ct = &rec[2 + HISTORY_GCM_IV_LEN];
        ct_len = rec_len - LEGACY_REC_OVERHEAD;
    } else {
        return NULL;
    }

    const uint8_t *tag = ct + ct_len;

    int ret = sg_aes256gcm_decrypt(key, iv, HISTORY_GCM_IV_LEN, aad_ptr, aad_len,
                                   ct, ct_len, tag, ct);
    if (ret != 0) {
        return NULL;
    }
    *pt_len = ct_len;
    return ct;
}

/* ============================================================
 * Keys of a slot
 * ============================================================ */
typedef struct {
    bool have_salt;
    uint8_t salt[HISTORY_SALT_LEN];
    uint8_t v3[HISTORY_MASTER_KEY_LEN];
    uint8_t legacy[HISTORY_MASTER_KEY_LEN];
} keys_t;

/* create: a contact without a salt gets one (before format v3) */
static esp_err_t keys_get(uint8_t slot, bool create, keys_t *k)
{
    memset(k, 0, sizeof(*k));
    esp_err_t err = history_get_salt(slot, k->salt, create);
    k->have_salt = err == ESP_OK;
    if (err != ESP_OK && (create || err != ESP_ERR_NVS_NOT_FOUND)) {
        ESP_LOGE(TAG, "No history salt for slot %u", slot);
        return err;
    }
    err = history_derive_legacy_key(slot, k->legacy);
    if (err == ESP_OK && k->have_salt) err = history_derive_v3_key(k->salt, k->v3);
    if (err != ESP_OK) sodium_memzero(k, sizeof(*k));
    return err;
}

static void keys_wipe(keys_t *k) { sodium_memzero(k, sizeof(*k)); }

/* ============================================================
 * The file, record by record. The caller holds the SD lock.
 * ============================================================ */

static uint32_t delivered_get(const history_header_t *h)
{
    return ((uint32_t)h->last_delivered_hi << 16) | h->last_delivered_idx;
}
static void delivered_set(history_header_t *h, uint32_t idx)
{
    h->last_delivered_idx = (uint16_t)idx;
    h->last_delivered_hi = (uint8_t)(idx >> 16);
}

/* The mark 0 stood for "none" and for "the first message": a new file says
 * which one it means */
static bool is_delivered(const history_header_t *h, uint32_t idx)
{
    uint32_t d = delivered_get(h);
    if (d == 0 && (h->marks & HISTORY_MARK_ZERO) && !(h->marks & HISTORY_MARK_FIRST)) return false;
    return idx <= d;
}

static void header_new(history_header_t *h, uint8_t slot, const keys_t *k)
{
    memset(h, 0, sizeof(*h));
    h->magic[0] = HISTORY_MAGIC_0;
    h->magic[1] = HISTORY_MAGIC_1;
    h->magic[2] = HISTORY_MAGIC_2;
    h->magic[3] = HISTORY_MAGIC_3;
    h->version = HISTORY_VERSION;
    h->slot_index = slot;
    h->rec_format = HISTORY_REC_FMT_V3;
    h->marks = HISTORY_MARK_ZERO;
    memcpy(h->salt, k->salt, HISTORY_SALT_LEN);
}

static uint16_t count16(uint32_t n) { return n < UINT16_MAX ? (uint16_t)n : UINT16_MAX; }

static bool header_read(FILE *f, history_header_t *h)
{
    return fseek(f, 0, SEEK_SET) == 0 && fread(h, 1, sizeof(*h), f) == sizeof(*h) && header_magic_ok(h);
}

static bool header_write(FILE *f, const history_header_t *h)
{
    return fseek(f, 0, SEEK_SET) == 0 && fwrite(h, 1, sizeof(*h), f) == sizeof(*h) && sg_cardfile_sync(f);
}

/* the length field of the record at pos; 0: none that can be right */
static uint32_t rec_len_at(FILE *f, uint32_t pos, uint32_t size, bool *io_ok)
{
    uint8_t b[2];
    if (pos + 2 > size) return 0;
    if (fseek(f, (long)pos, SEEK_SET) != 0 || fread(b, 1, 2, f) != 2) {
        *io_ok = false;
        return 0;
    }
    uint32_t rl = ((uint32_t)b[0] << 8) | b[1];
    return rl >= LEGACY_REC_OVERHEAD && rl <= REC_MAX ? rl : 0;
}

/* the record at pos into buf (REC_MAX): its length, 0 not read */
static uint32_t rec_read(FILE *f, uint32_t pos, uint32_t end, uint8_t *buf)
{
    bool io = true;
    uint32_t rl = rec_len_at(f, pos, end, &io);
    if (!rl || pos + rl > end) return 0;
    return fseek(f, (long)pos, SEEK_SET) == 0 && fread(buf, 1, rl, f) == rl ? rl : 0;
}

static void ring_add(hist_slot_t *s, uint32_t off, uint32_t rl)
{
    if (s->cnt == RING) {
        memmove(&s->off[0], &s->off[1], (RING - 1) * sizeof(s->off[0]));
        s->cnt--;
    }
    s->off[s->cnt++] = off;
    s->n++;
    s->end = off + rl;
}

/* ============================================================
 * A change is on record before the file is touched
 * ============================================================ */

/* The sealed record "hr_XX": these bytes belong at off in the slot's file.
 * It is written once the bytes are complete, here or in the file ".jnl",
 * and deleted once they are in the chat's file. */
#define REDO_MAGIC   0x4A
#define REDO_INLINE  1          /* the bytes follow in the record */
#define REDO_FILE    2          /* they are in ".jnl", under key */
#define REDO_INLINE_MAX 3072u
#define REDO_HEAD    24         /* a record's length, format and nonce, and a bit */
typedef struct __attribute__((packed)) {
    uint8_t magic;
    uint8_t kind;
    uint8_t salt[HISTORY_SALT_LEN];     /* of the file it is meant for */
    uint32_t off;
    uint32_t len;
    uint8_t key[crypto_stream_chacha20_ietf_KEYBYTES];
    /* what stood at off before and what belongs there: a record that an
     * older firmware left behind and went on without is not used */
    uint32_t size;                      /* of the file, when the bytes end elsewhere than those they replace; 0: they do not */
    bool begun;                         /* "before" is not the old any more: redo_move */
    uint8_t head_n;
    uint8_t before[REDO_HEAD];
    uint8_t after[REDO_HEAD];
} redo_t;

/* the bytes of ".jnl": a key of their own, so that nothing of them can be
 * read once the record is gone (they stay on the card's free clusters) */
typedef struct {
    FILE *f;
    uint8_t key[crypto_stream_chacha20_ietf_KEYBYTES];
    uint32_t block;
    size_t fill;
    uint8_t *b;                 /* JNL_STEP */
} jnl_t;
#define JNL_STEP 4096u          /* a whole number of cipher blocks (64) */

static void jnl_crypt(const uint8_t *key, uint32_t *block, uint8_t *b, size_t n)
{
    static const uint8_t nonce[crypto_stream_chacha20_ietf_NONCEBYTES];
    crypto_stream_chacha20_ietf_xor_ic(b, b, n, nonce, *block, key);
    *block += JNL_STEP / 64;
}

static bool jnl_flush(jnl_t *j)
{
    if (!j->fill) return true;
    jnl_crypt(j->key, &j->block, j->b, j->fill);
    bool ok = fwrite(j->b, 1, j->fill, j->f) == j->fill;
    j->fill = 0;
    return ok;
}

static bool jnl_open(jnl_t *j, uint8_t slot)
{
    memset(j, 0, sizeof(*j));
    if (sg_entropy_fill(j->key, sizeof(j->key)) != SG_ENTROPY_OK) return false;
    char path[PATH_LEN];
    hist_path(slot, "jnl", path);
    j->b = heap_caps_malloc(JNL_STEP, MALLOC_CAP_SPIRAM);
    j->f = j->b ? fopen(path, "wb") : NULL;
    return j->f != NULL;
}

static bool jnl_add(jnl_t *j, const uint8_t *p, size_t n)
{
    while (n) {
        size_t k = JNL_STEP - j->fill < n ? JNL_STEP - j->fill : n;
        memcpy(j->b + j->fill, p, k);
        j->fill += k;
        p += k;
        n -= k;
        if (j->fill == JNL_STEP && !jnl_flush(j)) return false;
    }
    return true;
}

static bool jnl_close(jnl_t *j, bool ok)
{
    if (j->f) {
        ok = ok && jnl_flush(j) && sg_cardfile_sync(j->f);
        if (fclose(j->f) != 0) ok = false;
    }
    if (j->b) heap_caps_free(j->b);
    j->f = NULL;
    j->b = NULL;
    return ok;
}

/* the bytes of r (behind it: body) into the slot's file */
static bool redo_apply(uint8_t slot, const redo_t *r, const uint8_t *body)
{
    char path[PATH_LEN], jp[PATH_LEN];
    hist_path(slot, "bin", path);
    FILE *f = fopen(path, "r+b");
    if (!f) return false;
    bool ok = fseek(f, (long)r->off, SEEK_SET) == 0;
    if (r->kind == REDO_INLINE) {
        ok = ok && fwrite(body, 1, r->len, f) == r->len;
    } else {
        hist_path(slot, "jnl", jp);
        FILE *in = fopen(jp, "rb");
        uint8_t *b = heap_caps_malloc(JNL_STEP, MALLOC_CAP_SPIRAM);
        uint32_t block = 0;
        ok = ok && in && b;
        for (uint32_t p = 0; ok && p < r->len;) {
            size_t k = r->len - p < JNL_STEP ? r->len - p : JNL_STEP;
            ok = fread(b, 1, k, in) == k;
            if (ok) {
                jnl_crypt(r->key, &block, b, k);
                ok = fwrite(b, 1, k, f) == k;
            }
            p += (uint32_t)k;
        }
        if (in) fclose(in);
        if (b) {
            sodium_memzero(b, JNL_STEP);
            heap_caps_free(b);
        }
    }
    if (ok) ok = sg_cardfile_sync(f);
    if (fclose(f) != 0) ok = false;
    return ok;
}

static bool redo_done(uint8_t slot, uint8_t kind)
{
    char key[16], path[PATH_LEN];
    redo_key(slot, key, sizeof(key));
    if (smp_storage_delete(key) != ESP_OK) return false;
    if (kind == REDO_FILE) {
        hist_path(slot, "jnl", path);
        remove(path);           /* it is written anew the next time anyway */
    }
    return true;
}

/* n bytes of a file from off on */
static bool bytes_at(uint8_t slot, const char *ext, uint32_t off, uint8_t *b, size_t n)
{
    char path[PATH_LEN];
    hist_path(slot, ext, path);
    FILE *f = fopen(path, "rb");
    bool ok = f && fseek(f, (long)off, SEEK_SET) == 0 && fread(b, 1, n, f) == n;
    if (f) fclose(f);
    return ok;
}

static bool redo_heads(uint8_t slot, redo_t *r, const uint8_t *body)
{
    r->head_n = r->len < REDO_HEAD ? (uint8_t)r->len : REDO_HEAD;
    if (!bytes_at(slot, "bin", r->off, r->before, r->head_n)) return false;
    if (r->kind == REDO_INLINE) {
        memcpy(r->after, body, r->head_n);
        return true;
    }
    uint32_t block = 0;
    if (!bytes_at(slot, "jnl", 0, r->after, r->head_n)) return false;
    jnl_crypt(r->key, &block, r->after, r->head_n);
    return true;
}

/* n of the bytes of r from pos on */
static bool redo_bytes(uint8_t slot, const redo_t *r, const uint8_t *body, uint32_t pos, uint8_t *out, size_t n)
{
    if (r->kind == REDO_INLINE) {
        memcpy(out, body + pos, n);
        return true;
    }
    /* the cipher's blocks have 64 bytes */
    uint8_t b[320];
    size_t in = pos % 64;
    uint32_t block = pos / 64;
    if (n > sizeof(b) - 64 || !bytes_at(slot, "jnl", pos - (uint32_t)in, b, in + n)) return false;
    jnl_crypt(r->key, &block, b, in + n);
    memcpy(out, b + in, n);
    sodium_memzero(b, sizeof(b));
    return true;
}

/* whole records from pos to the end of the file, and nothing else */
static bool records_from(uint8_t slot, uint32_t pos, uint32_t size, bool *read)
{
    char path[PATH_LEN];
    hist_path(slot, "bin", path);
    FILE *f = fopen(path, "rb");
    *read = f != NULL;
    while (*read && pos < size) {
        uint32_t rl = rec_len_at(f, pos, size, read);
        if (!rl || pos + rl > size) break;
        pos += rl;
    }
    if (f) fclose(f);
    return *read && pos == size;
}

/* What to do with a change on record. An older firmware may have been at
 * work in between: it does not know the record and appends its messages at
 * the end of the file, which is where a longer change still has to go. */
typedef enum {
    REDO_DROP,          /* not made: it does not fit, or nothing of it is in the file and messages came behind it */
    REDO_APPLY,
    REDO_THERE,         /* all of it is in the file, and messages came behind it */
    REDO_MOVE,          /* begun, and messages came behind the old end: they have to go behind the new one */
} redo_do_t;

/* *behind: where those messages begin. *read: the card said */
static redo_do_t redo_fits(uint8_t slot, const redo_t *r, const uint8_t *body, uint32_t size, uint32_t *behind, bool *read)
{
    uint8_t now[REDO_HEAD];
    if (r->head_n > REDO_HEAD || r->head_n == 0) return REDO_DROP;
    *read = bytes_at(slot, "bin", r->off, now, r->head_n);
    if (!*read) return REDO_DROP;
    /* what stands at off is the old, the new, or the beginning of the new and
     * then the old (the power went between two sectors) */
    int k = 0;
    while (k < r->head_n && now[k] == r->after[k]) k++;
    if (memcmp(now + k, r->before + k, (size_t)(r->head_n - k)) != 0) return REDO_DROP;
    if (!r->size || size == r->size) return REDO_APPLY;
    if (size < r->size) return REDO_DROP;
    const uint32_t end = r->off + r->len;
    const bool begun = r->begun || memcmp(now, r->before, r->head_n) != 0;
    if (end <= r->size) {
        /* it does not reach what came behind; only half of it is worse than
         * all or nothing. The bytes go in from the front to the back. */
        uint8_t a[REDO_HEAD], b[REDO_HEAD];
        if (!begun) return REDO_DROP;
        *read = bytes_at(slot, "bin", end - r->head_n, a, r->head_n) &&
                redo_bytes(slot, r, body, r->len - r->head_n, b, r->head_n);
        return !*read ? REDO_DROP : memcmp(a, b, r->head_n) == 0 ? REDO_THERE : REDO_APPLY;
    }
    /* the file grew. By this change, as far as its bytes are there: the size
     * comes last, or earlier after a write error */
    uint32_t p = r->size;
    const uint32_t to = size < end ? size : end;
    bool same = true;
    while (same && p < to) {
        uint8_t a[128], b[128];
        size_t n = to - p < sizeof(a) ? to - p : sizeof(a), i = 0;
        *read = bytes_at(slot, "bin", p, a, n) && redo_bytes(slot, r, body, p - r->off, b, n);
        if (!*read) return REDO_DROP;
        while (i < n && a[i] == b[i]) i++;
        same = i == n;
        p += (uint32_t)i;
    }
    if (same) return size <= end ? REDO_APPLY : REDO_THERE;
    /* by an older firmware, from p on; its first bytes may look like ours */
    for (uint32_t back = 0; back < 4 && p - back >= r->size; back++) {
        *behind = p - back;
        if (records_from(slot, *behind, size, read))
            return *behind == r->size && !begun ? REDO_DROP : REDO_MOVE;
        if (!*read) return REDO_DROP;
    }
    return REDO_DROP;
}

/* The change becomes real with the record, then goes into the file. False:
 * not made, or made and not yet in the file: slot_look finishes it, so the
 * caller must not use the slot before. */
static bool redo_make(uint8_t slot, hist_slot_t *s, redo_t *r, const uint8_t *body)
{
    char key[16];
    if (!redo_heads(slot, r, body)) return false;
    redo_key(slot, key, sizeof(key));
    size_t n = sizeof(*r) + (r->kind == REDO_INLINE ? r->len : 0);
    uint8_t *b = heap_caps_malloc(n, MALLOC_CAP_SPIRAM);
    if (!b) return false;
    r->magic = REDO_MAGIC;
    memcpy(b, r, sizeof(*r));
    if (r->kind == REDO_INLINE) memcpy(b + sizeof(*r), body, r->len);
    if (s) s->ready = false;
    bool ok = smp_storage_save_blob_sync(key, b, n) == ESP_OK;
    sodium_memzero(b, n);
    heap_caps_free(b);
    if (!ok) return false;
    ok = redo_apply(slot, r, body) && redo_done(slot, r->kind);
    if (s) s->ready = ok;
    return ok;
}

/* The change r with the messages from behind to the end of the file after
 * it: one longer change in its place. Its record replaces the old one in one
 * write; until then the old one counts, and its bytes are still there. */
static bool redo_move(uint8_t slot, const redo_t *old, const uint8_t *body, uint32_t behind, uint32_t size)
{
    redo_t r = *old;
    char path[PATH_LEN];
    uint8_t *b = heap_caps_malloc(JNL_STEP, MALLOC_CAP_SPIRAM);
    hist_path(slot, "bin", path);
    FILE *in = b ? fopen(path, "rb") : NULL, *out = NULL;
    bool ok = in && fseek(in, (long)behind, SEEK_SET) == 0;
    jnl_t j;
    memset(&j, 0, sizeof(j));
    if (old->kind == REDO_INLINE) {
        ok = ok && jnl_open(&j, slot) && jnl_add(&j, body, old->len);
        memcpy(r.key, j.key, sizeof(r.key));
    } else {
        /* behind what ".jnl" holds, in the same stream of the cipher */
        hist_path(slot, "jnl", path);
        out = ok ? fopen(path, "r+b") : NULL;
        ok = out && fseek(out, (long)old->len, SEEK_SET) == 0;
    }
    for (uint32_t p = behind, to = old->len; ok && p < size;) {
        const size_t at = to % 64;
        const size_t n = size - p < JNL_STEP - at ? size - p : JNL_STEP - at;
        ok = fread(b + at, 1, n, in) == n;
        if (ok && !out) {
            ok = jnl_add(&j, b + at, n);
        } else if (ok) {
            uint32_t block = to / 64;
            jnl_crypt(r.key, &block, b, at + n);
            ok = fwrite(b + at, 1, n, out) == n;
        }
        p += (uint32_t)n;
        to += (uint32_t)n;
    }
    if (in) fclose(in);
    if (out) {
        ok = ok && sg_cardfile_sync(out);
        if (fclose(out) != 0) ok = false;
    } else {
        ok = jnl_close(&j, ok);
    }
    sodium_memzero(j.key, sizeof(j.key));
    if (b) heap_caps_free(b);
    r.kind = REDO_FILE;
    r.begun = true;
    r.len = old->len + (size - behind);
    r.size = size;
    ok = ok && redo_make(slot, NULL, &r, NULL);
    sodium_memzero(&r, sizeof(r));
    return ok;
}

/* After a start: a change that a cut or an error left on record */
/* What is to be done with the change in b (n bytes of a record). *here
 * false: it is not for the file on this card. *ok false: the card or the
 * memory do not say now. */
static redo_do_t redo_judge(uint8_t slot, const uint8_t *b, size_t n, uint32_t *size, uint32_t *behind, bool *ok, bool *here)
{
    const redo_t *r = (const redo_t *)b;
    char path[PATH_LEN];
    *here = false;
    hist_path(slot, "bin", path);
    int there = sg_cardfile_is(path, size);
    if (there < 0) *ok = false;
    if (there != 1 || *size < r->off) return REDO_DROP;     /* another card, perhaps since before the start */
    *here = !s_card_went;
    if (r->kind == REDO_FILE) {
        uint32_t js = 0;
        hist_path(slot, "jnl", path);
        int jt = sg_cardfile_is(path, &js);
        if (jt < 0) *ok = false;
        if (jt != 1 || js < r->len) return REDO_DROP;       /* longer: redo_move was interrupted */
    }
    /* meant for this file, not for one of another contact */
    history_header_t h;
    hist_path(slot, "bin", path);
    FILE *f = fopen(path, "rb");
    if (!f) *ok = false;
    bool same = f && header_read(f, &h) && sodium_memcmp(h.salt, r->salt, HISTORY_SALT_LEN) == 0;
    if (f) fclose(f);
    if (!same) {
        *here = true;           /* the chat was cleared: it is for nothing any more */
        return REDO_DROP;
    }
    redo_do_t what = redo_fits(slot, r, b + sizeof(*r), *size, behind, ok);
    *here |= what != REDO_DROP;
    return what;
}

static bool redo_valid(const uint8_t *b, size_t n)
{
    const redo_t *r = (const redo_t *)b;
    return n >= sizeof(*r) && r->magic == REDO_MAGIC &&
           (r->kind == REDO_FILE ? n == sizeof(*r) : r->kind == REDO_INLINE && n == sizeof(*r) + r->len);
}

/* A change that was stopped when its card went, and another card came: it
 * waits as "hp_XX" for the file it is for, which may be half changed. */
static void park_key(uint8_t slot, char *key, size_t cap) { snprintf(key, cap, "hp_%02x", slot); }

/* true: it is the change to be finished again (as "hr_XX") */
static bool redo_unpark(uint8_t slot, uint8_t *b, size_t cap)
{
    char key[16], to[16];
    size_t n = 0;
    park_key(slot, key, sizeof(key));
    if (!smp_storage_exists(key) || smp_storage_load_blob(key, b, cap, &n) != ESP_OK || !redo_valid(b, n)) return false;
    uint32_t size = 0, behind = 0;
    bool ok = true, here = false;
    if (redo_judge(slot, b, n, &size, &behind, &ok, &here) == REDO_DROP || !ok) return false;
    redo_key(slot, to, sizeof(to));
    return smp_storage_save_blob_sync(to, b, n) == ESP_OK && smp_storage_delete(key) == ESP_OK;
}

static bool redo_finish(uint8_t slot)
{
    char key[16];
    redo_key(slot, key, sizeof(key));
    bool stopped = smp_storage_exists(key);
    if (!stopped) {
        char park[16];
        park_key(slot, park, sizeof(park));
        if (!smp_storage_exists(park)) return true;
    }
    size_t cap = sizeof(redo_t) + REDO_INLINE_MAX, n = 0;
    uint8_t *b = heap_caps_malloc(cap, MALLOC_CAP_SPIRAM);
    if (!b) return false;
    if (!stopped && !redo_unpark(slot, b, cap)) {
        sodium_memzero(b, cap);
        heap_caps_free(b);
        return true;
    }
    esp_err_t err = smp_storage_load_blob(key, b, cap, &n);
    const redo_t *r = (const redo_t *)b;
    bool ok = true;
    if (err != ESP_OK && err != ESP_ERR_INVALID_SIZE && err != ESP_ERR_INVALID_CRC) {
        ok = false;             /* not read now: asked again */
    } else if (err != ESP_OK || !redo_valid(b, n)) {
        ok = redo_done(slot, err == ESP_OK && n >= sizeof(*r) ? r->kind : 0);
    } else {
        uint32_t size = 0, behind = 0;
        bool here = false;
        redo_do_t what = redo_judge(slot, b, n, &size, &behind, &ok, &here);
        if (ok && what == REDO_DROP && here) ESP_LOGW(TAG, "Slot %u: an older firmware went on, an old change is dropped", slot);
        if (ok && what == REDO_APPLY) {
            ok = redo_apply(slot, r, b + sizeof(*r));
            if (ok) ESP_LOGW(TAG, "Slot %u: an interrupted change of a message was finished", slot);
        }
        if (ok && what == REDO_MOVE) {
            ok = redo_move(slot, r, b + sizeof(*r), behind, size);
            if (ok) ESP_LOGW(TAG, "Slot %u: an interrupted change was finished before what an older firmware appended", slot);
        } else if (ok && what == REDO_DROP && !here) {
            char park[16];
            park_key(slot, park, sizeof(park));
            ESP_LOGW(TAG, "Slot %u: an interrupted change waits for the card it is for", slot);
            ok = smp_storage_save_blob_sync(park, b, n) == ESP_OK && redo_done(slot, 0);
        } else if (ok) {
            ok = redo_done(slot, r->kind);
        }
    }
    sodium_memzero(b, cap);
    heap_caps_free(b);
    return ok;
}

/* new_rec (new_len bytes) in place of the old_len bytes at off; s is right
 * again afterwards, or not ready (false) */
static bool rec_replace(uint8_t slot, const keys_t *k, hist_slot_t *s, uint32_t off, uint32_t old_len,
                        const uint8_t *new_rec, uint32_t new_len)
{
    uint32_t tail = new_len == old_len ? 0 : s->end - (off + old_len);
    uint32_t len = new_len + tail, end = s->end;
    redo_t r = { .off = off, .len = len, .size = new_len != old_len ? end : 0 };
    memcpy(r.salt, k->salt, HISTORY_SALT_LEN);
    bool ok;
    char path[PATH_LEN];
    hist_path(slot, "bin", path);
    if (len <= REDO_INLINE_MAX) {
        r.kind = REDO_INLINE;
        uint8_t *b = heap_caps_malloc(len, MALLOC_CAP_SPIRAM);
        if (!b) return false;
        memcpy(b, new_rec, new_len);
        ok = true;
        if (tail) {
            FILE *f = fopen(path, "rb");
            ok = f && fseek(f, (long)(off + old_len), SEEK_SET) == 0 && fread(b + new_len, 1, tail, f) == tail;
            if (f) fclose(f);
        }
        ok = ok && redo_make(slot, s, &r, b);
        heap_caps_free(b);
    } else {
        r.kind = REDO_FILE;
        jnl_t j;
        ok = jnl_open(&j, slot) && jnl_add(&j, new_rec, new_len);
        FILE *f = ok && tail ? fopen(path, "rb") : NULL;
        uint8_t *b = heap_caps_malloc(JNL_STEP, MALLOC_CAP_SPIRAM);
        if (tail) ok = ok && f && b && fseek(f, (long)(off + old_len), SEEK_SET) == 0;
        for (uint32_t p = 0; ok && p < tail;) {
            size_t n = tail - p < JNL_STEP ? tail - p : JNL_STEP;
            ok = fread(b, 1, n, f) == n && jnl_add(&j, b, n);
            p += (uint32_t)n;
        }
        if (f) fclose(f);
        if (b) heap_caps_free(b);
        memcpy(r.key, j.key, sizeof(r.key));
        ok = jnl_close(&j, ok);
        sodium_memzero(j.key, sizeof(j.key));
        ok = ok && redo_make(slot, s, &r, NULL);
    }
    sodium_memzero(&r, sizeof(r));
    if (!ok) return false;
    uint32_t add = new_len - old_len;       /* modulo 2^32: it may be less */
    for (uint32_t i = 0; i < s->cnt; i++) if (s->off[i] > off) s->off[i] += add;
    s->end = end + add;
    return true;
}

/* ============================================================
 * The first look at a chat after a start
 * ============================================================ */

/* Older firmware rewrote a file through ".tmp" and a rename. After a cut
 * there: ".tmp" alone is the whole new file; next to the file it is an
 * unfinished one, or the same file under a second name. False: the card
 * did not answer. */
static bool legacy_rewrite(uint8_t slot)
{
    char path[PATH_LEN], tmp[PATH_LEN], old[PATH_LEN], spare[PATH_LEN];
    hist_path(slot, "bin", path);
    hist_path(slot, "tmp", tmp);
    hist_path(slot, "old", old);
    hist_path(slot, "spr", spare);
    const char *twin[1] = { tmp };
    if (!sg_cardfile_part_finish(path, twin, 1, spare)) return false;
    uint32_t nt = 0, nb = 0;
    int have = sg_cardfile_is(path, &nb), t = sg_cardfile_is(tmp, &nt);
    if (have < 0 || t < 0) return false;
    if (t && nb <= HISTORY_HEADER_SIZE && nt > HISTORY_HEADER_SIZE) {
        /* the file was gone already and the new one not yet named (or a
         * cut stopped this copy: its size is written last) */
        ESP_LOGW(TAG, "Slot %u: history rewrite of an older firmware completed", slot);
        return sg_cardfile_copy(tmp, 0, path) && remove(tmp) == 0;
    }
    if (t) {
        int same = have ? sg_cardfile_twins(path, tmp) : 0;
        if (same < 0) return false;
        if (same) {
            ESP_LOGW(TAG, "Slot %u: the history file had two names", slot);
            return sg_cardfile_part(path, twin, 1, spare);
        }
        if (remove(tmp) != 0) return false;
        ESP_LOGW(TAG, "Slot %u: unfinished history rewrite dropped", slot);
    }
    /* the same for a file it was about to set aside as ".old" */
    int o = have ? sg_cardfile_is(old, NULL) : 0;
    if (o < 0) return false;
    if (o) {
        int same = sg_cardfile_twins(path, old);
        if (same < 0) return false;
        const char *told[1] = { old };
        if (same) return sg_cardfile_part(path, told, 1, spare);
    }
    return true;
}

/* does the record at pos open as number idx? *shift: tried as idx + 1 to
 * idx + max too, and set to what fitted */
static bool rec_opens(FILE *f, uint32_t pos, uint32_t end, uint8_t slot, const keys_t *k, uint8_t *buf, uint32_t idx,
                      uint32_t from, uint32_t max, uint32_t *shift)
{
    uint8_t *keep = max ? heap_caps_malloc(REC_MAX, MALLOC_CAP_SPIRAM) : NULL;
    uint32_t rl = rec_read(f, pos, end, buf);
    bool ok = false;
    if (keep) memcpy(keep, buf, rl);
    for (uint32_t d = from; rl && !ok && d <= max && (keep || d == from); d++) {
        bool v3 = false;
        size_t n = 0;
        if (d != from) memcpy(buf, keep, rl);
        ok = history_open_record(buf, (uint16_t)rl, idx + d, slot, k->legacy, k->have_salt ? k->v3 : NULL, &v3, &n) != NULL;
        if (ok && shift) *shift = d;
    }
    if (keep) heap_caps_free(keep);
    return ok;
}

static int salt_from_file(uint8_t slot, uint8_t *salt)
{
    if (!smp_storage_sd_available() || !sd_lock()) return -1;
    char path[PATH_LEN];
    hist_path(slot, "bin", path);
    uint32_t size = 0;
    int rc = sg_cardfile_is(path, &size);
    history_header_t h;
    uint8_t *buf = NULL;
    keys_t k = { .have_salt = true };
    FILE *f = rc == 1 && size > HISTORY_HEADER_SIZE ? fopen(path, "rb") : NULL;
    if (rc == 1) rc = size <= HISTORY_HEADER_SIZE ? 0 : f && (buf = heap_caps_malloc(REC_MAX, MALLOC_CAP_SPIRAM)) != NULL ? 1 : -1;
    if (rc == 1 && !header_read(f, &h)) rc = 0;
    if (rc == 1 && h.rec_format != HISTORY_REC_FMT_V3) rc = 0;
    if (rc == 1) {
        memcpy(k.salt, h.salt, HISTORY_SALT_LEN);
        if (history_derive_v3_key(k.salt, k.v3) != ESP_OK || history_derive_legacy_key(slot, k.legacy) != ESP_OK) rc = -1;
    }
    if (rc == 1) {
        /* one of the first records: a single damaged one does not hide it */
        bool opens = false, io = true;
        uint32_t pos = HISTORY_HEADER_SIZE;
        for (uint32_t i = 0; i < 8 && !opens && io && pos < size; i++) {
            uint32_t rl = rec_len_at(f, pos, size, &io);
            if (!rl || pos + rl > size) break;
            opens = rec_opens(f, pos, size, slot, &k, buf, i, 0, 0, NULL);
            pos += rl;
        }
        rc = opens ? 1 : io ? 0 : -1;
    }
    if (rc == 1) memcpy(salt, k.salt, HISTORY_SALT_LEN);
    if (f) fclose(f);
    if (buf) {
        sodium_memzero(buf, REC_MAX);
        heap_caps_free(buf);
    }
    keys_wipe(&k);
    sd_unlock();
    return rc;
}

/* A cut of an older firmware could leave a count that is one too high, and
 * every later message got a number that does not fit its place: "stored",
 * but not readable. They get their right numbers here. *moved: by how much
 * the last ones moved. False: the card did not answer. */
static bool renumber(uint8_t slot, const keys_t *k, hist_slot_t *s, uint32_t max, uint32_t *moved)
{
    char path[PATH_LEN];
    hist_path(slot, "bin", path);
    *moved = 0;
    FILE *f = fopen(path, "rb");
    uint8_t *buf = heap_caps_malloc(REC_MAX, MALLOC_CAP_SPIRAM);
    if (!f || !buf) {
        if (f) fclose(f);
        if (buf) heap_caps_free(buf);
        return false;
    }
    if (max > 64) max = 64;
    /* the first record with another number, and the bytes from there on */
    uint32_t d = 0, first = UINT32_MAX, first_off = 0, pos = HISTORY_HEADER_SIZE;
    jnl_t j;
    bool ok = true, io = true;
    for (uint32_t i = 0; ok && i < s->n; i++) {
        uint32_t rl = rec_len_at(f, pos, s->end, &io);
        if (!rl) { ok = false; break; }
        bool fits = rec_opens(f, pos, s->end, slot, k, buf, i, d, max, &d);
        if (d && first == UINT32_MAX) {
            first = i;
            first_off = pos;
            ok = jnl_open(&j, slot);
        }
        if (first != UINT32_MAX && ok) {
            uint8_t *rec = NULL;
            size_t n = 0;
            if (fits && buf[2] == HISTORY_REC_FMT_V3)
                rec = history_seal(k->v3, i, buf + 3 + HISTORY_GCM_IV_LEN, rl - V3_REC_OVERHEAD, &n);
            else if (rec_read(f, pos, s->end, buf) != rl)      /* a damaged one stays as it is */
                ok = false;
            if (fits && !rec) ok = false;
            ok = ok && jnl_add(&j, rec ? rec : buf, rl);
            free(rec);
        }
        pos += rl;
    }
    fclose(f);
    sodium_memzero(buf, REC_MAX);
    heap_caps_free(buf);
    if (first == UINT32_MAX) return ok;
    redo_t r = { .kind = REDO_FILE, .off = first_off, .len = s->end - first_off, .size = s->end };
    memcpy(r.salt, k->salt, HISTORY_SALT_LEN);
    memcpy(r.key, j.key, sizeof(r.key));
    ok = jnl_close(&j, ok);
    ok = ok && redo_make(slot, s, &r, NULL);
    sodium_memzero(&r, sizeof(r));
    sodium_memzero(j.key, sizeof(j.key));
    s->ready = false;               /* the look is not over */
    if (ok) {
        *moved = d;
        ESP_LOGW(TAG, "Slot %u: %lu message(s) can be read again", slot, (unsigned long)(s->n - first));
    }
    return ok;
}

/* the device's own line about the history, as record number n */
static uint8_t *damage_line(const keys_t *k, uint32_t n, size_t *len)
{
    history_message_t *m = heap_caps_calloc(1, sizeof(*m), MALLOC_CAP_SPIRAM);
    if (!m) return NULL;
    m->direction = HISTORY_DIR_RECEIVED;
    m->timestamp = time(NULL);
    m->flags = HISTORY_FLAG_INFO | HISTORY_FLAG_INFO_REC;
    m->text[0] = 'H';               /* SG_INFO_HISTORY_DAMAGED */
    m->text_len = 1;
    size_t pl = 0;
    uint8_t *pt = history_pack(m, 0, &pl), *rec = pt ? history_seal(k->v3, n, pt, pl, len) : NULL;
    free(pt);
    heap_caps_free(m);
    return rec;
}

/* From s->end on nothing can be read. Those bytes go to ".old", then the
 * chat goes on behind what is good, with a line that says so. */
static bool set_aside(uint8_t slot, const keys_t *k, hist_slot_t *s, history_header_t *h)
{
    char path[PATH_LEN], old[PATH_LEN];
    hist_path(slot, "bin", path);
    hist_path(slot, "old", old);
    ESP_LOGE(TAG, "Slot %u: the history is damaged behind message %lu, set aside", slot, (unsigned long)s->n);
    if (!sg_cardfile_copy(path, s->end, old)) return false;
    size_t rl = 0;
    uint8_t *rec = damage_line(k, s->n, &rl);
    if (!rec) return false;
    FILE *f = fopen(path, "r+b");
    bool ok = f && fseek(f, (long)s->end, SEEK_SET) == 0 && fwrite(rec, 1, rl, f) == rl && fflush(f) == 0 &&
              ftruncate(fileno(f), (long)(s->end + rl)) == 0 && fsync(fileno(f)) == 0;
    free(rec);
    if (ok) {
        ring_add(s, s->end, (uint32_t)rl);
        h->msg_count = count16(s->n);
        if (h->unread_count < UINT16_MAX) h->unread_count++;
        ok = header_write(f, h);
    }
    if (f && fclose(f) != 0) ok = false;
    return ok;
}

/* The slot's file as it is after whatever happened, put right where it has
 * to be. ESP_OK: s->ready, or no salt and so no chat. */
static esp_err_t slot_look(uint8_t slot, const keys_t *k, hist_slot_t *s)
{
    char path[PATH_LEN];
    hist_path(slot, "bin", path);
    memset(s, 0, sizeof(*s));
    if (!legacy_rewrite(slot) || !redo_finish(slot)) return ESP_FAIL;

    uint32_t size = 0;
    int there = sg_cardfile_is(path, &size);
    if (there < 0) return ESP_FAIL;
    if (!there) {
        s->ready = k->have_salt;
        return ESP_OK;
    }
    history_header_t h;
    memset(&h, 0, sizeof(h));
    FILE *f = fopen(path, "rb");
    if (!f) return ESP_FAIL;
    if (size >= HISTORY_HEADER_SIZE && fread(&h, 1, sizeof(h), f) != sizeof(h)) {
        fclose(f);
        return ESP_FAIL;
    }
    if (size >= HISTORY_HEADER_SIZE && memcmp(&h, SG_CARDFILE_GONE, SG_CARDFILE_GONE_LEN) == 0) {
        /* it was being deleted */
        fclose(f);
        if (!history_files_gone(slot)) return ESP_FAIL;
        s->ready = k->have_salt;
        return ESP_OK;
    }
    bool good = size >= HISTORY_HEADER_SIZE && header_magic_ok(&h) &&
                (h.rec_format == HISTORY_REC_FMT_V3 || h.rec_format == HISTORY_REC_FMT_LEGACY);
    if (good && h.rec_format == HISTORY_REC_FMT_V3 &&
        (!k->have_salt || sodium_memcmp(h.salt, k->salt, HISTORY_SALT_LEN) != 0)) {
        /* Written for a former contact of this slot: never shown for this one */
        fclose(f);
        ESP_LOGW(TAG, "Slot %u: the history file belongs to a former contact", slot);
        if (!k->have_salt) return ESP_OK;
        if (!history_files_gone(slot)) return ESP_FAIL;
        s->ready = true;
        return ESP_OK;
    }
    if (!k->have_salt && good) {
        /* legacy records only: read with the slot's old key */
    } else if (!k->have_salt) {
        fclose(f);
        return ESP_OK;
    }

    history_header_t was = h;
    bool sure = good;               /* its header says how many there should be */
    if (!good) {
        /* nothing in it yet, or its first bytes are damaged: the salt and
         * the key are known without it */
        header_new(&h, slot, k);
        uint8_t *buf = heap_caps_malloc(REC_MAX, MALLOC_CAP_SPIRAM);
        good = size <= HISTORY_HEADER_SIZE || (buf && rec_opens(f, HISTORY_HEADER_SIZE, size, slot, k, buf, 0, 0, 0, NULL));
        if (buf) {
            sodium_memzero(buf, REC_MAX);
            heap_caps_free(buf);
        }
        memset(&was, 0, sizeof(was));
    }

    s->end = HISTORY_HEADER_SIZE;
    bool io = true;
    while (good && s->end < size) {
        uint32_t rl = rec_len_at(f, s->end, size, &io);
        if (!rl || s->end + rl > size) break;
        ring_add(s, s->end, rl);
    }
    bool last_fits = true;
    if (io && s->n) {
        uint8_t *buf = heap_caps_malloc(REC_MAX, MALLOC_CAP_SPIRAM);
        last_fits = buf && rec_opens(f, s->off[s->cnt - 1], s->end, slot, k, buf, s->n - 1, 0, 0, NULL);
        if (!buf) io = false;
        else {
            sodium_memzero(buf, REC_MAX);
            heap_caps_free(buf);
        }
    }
    fclose(f);
    if (!io) return ESP_FAIL;

    uint32_t counted = was.msg_count;
    if (!last_fits && k->have_salt) {
        uint32_t moved = 0;
        if (!renumber(slot, k, s, counted > s->n ? counted - s->n : 8, &moved)) return ESP_FAIL;
        uint32_t d = delivered_get(&h);
        delivered_set(&h, d > moved ? d - moved : 0);
    }
    bool rest = size > s->end;
    if (k->have_salt && rest && (!sure || counted > s->n)) {
        /* bytes that should be messages */
        if (!set_aside(slot, k, s, &h)) return ESP_FAIL;
        s->ready = true;
        return ESP_OK;
    }
    h.msg_count = count16(s->n);
    if (h.unread_count > h.msg_count) h.unread_count = h.msg_count;
    if (k->have_salt && (rest || size < HISTORY_HEADER_SIZE || memcmp(&h, &was, sizeof(h)) != 0)) {
        ESP_LOGW(TAG, "Slot %u: header put right, %lu message(s) (it said %lu)%s", slot, (unsigned long)s->n,
                 (unsigned long)counted, rest ? ", half a record at the end cut off" : "");
        f = fopen(path, "r+b");
        bool ok = f && (!rest || (ftruncate(fileno(f), (long)s->end) == 0 && fsync(fileno(f)) == 0)) && header_write(f, &h);
        if (f && fclose(f) != 0) ok = false;
        if (!ok) return ESP_FAIL;
    }
    s->ready = true;
    return ESP_OK;
}

/* The slot's state, looked at when it is not known. The caller holds the
 * SD lock; *out only with ESP_OK. */
static esp_err_t slot_get(uint8_t slot, const keys_t *k, hist_slot_t **out)
{
    if (!s_slot[slot]) s_slot[slot] = heap_caps_calloc(1, sizeof(hist_slot_t), MALLOC_CAP_SPIRAM);
    if (!s_slot[slot]) return ESP_ERR_NO_MEM;
    *out = s_slot[slot];
    if ((*out)->ready) return ESP_OK;
    esp_err_t err = slot_look(slot, k, *out);
    if (err != ESP_OK) {
        (*out)->ready = false;
        ESP_LOGE(TAG, "Slot %u: the history cannot be used now", slot);
    }
    return err;
}

/* A call for this chat failed on the card. A short message may still get
 * through where a longer one does not, so a call that worked says nothing:
 * the count is forgotten with time. */
static void slot_failed(uint8_t slot)
{
    int64_t now = esp_timer_get_time() / 1000;
    int at = -1, room = -1;
    for (int i = 0; i < BAD_SLOTS; i++) {
        if (s_bad[i].tries && now - s_bad[i].since_ms > ((int64_t)BAD_FORGET_MS << s_bad[i].moved)) s_bad[i].tries = 0;
        if (s_bad[i].tries && s_bad[i].slot == slot) at = i;
        if (!s_bad[i].tries) room = i;
    }
    if (at < 0 && room < 0) return;             /* so many at once: it is the card */
    if (at < 0) {
        at = room;
        s_bad[at].slot = slot;
        s_bad[at].moved = 0;
        s_bad[at].since_ms = now;
    }
    if (s_bad[at].tries < BAD_TRIES) s_bad[at].tries++;
}

/* Only this chat's file fails: what can be read of it goes to other
 * clusters. slot_look then says in the chat what is missing. The caller
 * holds the SD lock. */
static void rescue_if_due(uint8_t slot)
{
    for (int i = 0; i < BAD_SLOTS; i++) {
        if (s_bad[i].slot != slot || s_bad[i].tries < BAD_TRIES ||
            esp_timer_get_time() / 1000 - s_bad[i].since_ms < ((int64_t)BAD_MS << s_bad[i].moved)) continue;
        char path[PATH_LEN], spare[PATH_LEN];
        hist_path(slot, "bin", path);
        hist_path(slot, "spr", spare);
        uint32_t lost = 0;
        bool ok = sg_cardfile_rescue(path, spare, &lost);
        ESP_LOGE(TAG, "Slot %u: its file fails again and again, %s (%lu bytes not read)", slot,
                 ok ? "moved to another place" : "the card does not take it elsewhere either", (unsigned long)lost);
        if (s_slot[slot]) s_slot[slot]->ready = false;
        s_bad[i].tries = 1;
        s_bad[i].since_ms = esp_timer_get_time() / 1000;
        if (s_bad[i].moved < 6) s_bad[i].moved++;
        return;
    }
}

void smp_history_card_gone(void)
{
    s_card_went = true;
    if (!sd_lock()) return;
    for (int i = 0; i < HISTORY_MAX_SLOTS; i++) {
        if (s_slot[i]) memset(s_slot[i], 0, sizeof(*s_slot[i]));
    }
    memset(s_bad, 0, sizeof(s_bad));    /* it was the card, not one chat's file */
    sd_unlock();
}

bool smp_history_card_went(void) { return s_card_went; }

void smp_history_card_back(void)
{
    if (!s_initialized && smp_history_init() != ESP_OK) return;
    if (sd_lock()) {
        mkdir("/sdcard/simplego", 0755);
        mkdir(SG_PROFILE_DATA_DIR, 0755);       /* perhaps a card that was never here */
        sd_unlock();
    }
    /* what a start does before the chat list shows */
    sg_timed_boot_run();
    timed_card_back();
    smp_history_summaries_reload();
}

void smp_history_hold(uint8_t slot, bool on)
{
    if (slot < HISTORY_MAX_SLOTS) s_on_hold[slot] = on;
}

/* what every call begins with: keys and state; the SD lock is held when it
 * returns ESP_OK */
static esp_err_t slot_begin(uint8_t slot, bool create, keys_t *k, hist_slot_t **s)
{
    if (!s_initialized) return ESP_ERR_INVALID_STATE;
    if (!smp_storage_sd_available()) return ESP_ERR_INVALID_STATE;  /* not: there is no such message */
    if (slot >= HISTORY_MAX_SLOTS) return ESP_ERR_INVALID_ARG;
    if (s_on_hold[slot]) return ESP_ERR_INVALID_STATE;
    history_apply_new_contact(slot);
    esp_err_t err = keys_get(slot, create, k);
    if (err != ESP_OK) return err;
    if (!sd_lock()) {
        ESP_LOGE(TAG, "storage lock timeout (slot %u)", slot);
        keys_wipe(k);
        return ESP_ERR_TIMEOUT;
    }
    rescue_if_due(slot);
    err = slot_get(slot, k, s);
    if (err != ESP_OK) {
        if (err == ESP_FAIL) slot_failed(slot);
        sd_unlock();
        keys_wipe(k);
    }
    return err;
}

/* ============================================================
 * Append: one message as the next record. It is on the card before the
 * header counts it; the size in the directory comes last, so a cut leaves
 * the whole record or none.
 * ============================================================ */
static esp_err_t history_append(uint8_t slot, const history_message_t *msg)
{
    if (!msg) return ESP_ERR_INVALID_ARG;
    keys_t k;
    hist_slot_t *s = NULL;
    esp_err_t err = slot_begin(slot, true, &k, &s);
    if (err != ESP_OK) return err;

    size_t pl = 0, rl = 0;
    uint8_t *pt = history_pack(msg, 0, &pl);
    uint8_t *rec = pt ? history_seal(k.v3, s->n, pt, pl, &rl) : NULL;
    if (pt) {
        sodium_memzero(pt, pl);
        free(pt);
    }
    char path[PATH_LEN];
    hist_path(slot, "bin", path);
    history_header_t h;
    bool ok = false;
    s->ready = false;               /* until everything is on the card */
    FILE *f = rec ? fopen(path, s->end ? "r+b" : "wb") : NULL;
    if (f && !s->end) {
        header_new(&h, slot, &k);
        s->end = HISTORY_HEADER_SIZE;
        ok = fwrite(&h, 1, sizeof(h), f) == sizeof(h);
    } else if (f) {
        ok = header_read(f, &h) && fseek(f, (long)s->end, SEEK_SET) == 0;
        if (h.rec_format == HISTORY_REC_FMT_LEGACY) {
            /* Legacy file: keep old records, append v3 from now on */
            h.rec_format = HISTORY_REC_FMT_V3;
            memcpy(h.salt, k.salt, HISTORY_SALT_LEN);
        }
    }
    ok = ok && fwrite(rec, 1, rl, f) == rl && sg_cardfile_sync(f);
    if (ok) {
        h.msg_count = count16(s->n + 1);
        if (msg->direction == HISTORY_DIR_RECEIVED && h.unread_count < UINT16_MAX) h.unread_count++;
        ok = header_write(f, &h);
    }
    if (f && fclose(f) != 0) ok = false;
    if (ok) {
        ring_add(s, s->end, (uint32_t)rl);
        if (msg->direction == HISTORY_DIR_RECEIVED && msg->relay_id_len) {
            s->rx_known = true;
            s->rx_len = msg->relay_id_len;
            memcpy(s->rx_id, msg->relay_id, HISTORY_RELAY_ID_MAX);
            s->rx_no = msg->relay_no;
        }
        s->ready = true;
        ESP_LOGI(TAG, "Appended msg #%lu to slot %u (%u bytes, v3)", (unsigned long)(s->n - 1), slot, (unsigned)rl);
    } else {
        ESP_LOGE(TAG, "Write failed for history of slot %u", slot);
    }
    if (rec && !ok) slot_failed(slot);
    free(rec);
    sd_unlock();
    keys_wipe(&k);
    return ok ? ESP_OK : ESP_FAIL;
}

/* Is this part of the relay's message in the chat already? The relay
 * repeats only the last message it got no ACK for, so the newest received
 * record tells: the parts of one message are stored in their order. */
int smp_history_has_relay(uint8_t slot, const uint8_t *id, uint8_t len, uint16_t no)
{
    if (!id || !len || len > HISTORY_RELAY_ID_MAX) return 0;
    keys_t k;
    hist_slot_t *s = NULL;
    if (slot_begin(slot, true, &k, &s) != ESP_OK) return -1;
    int rc = 0;
    if (!s->rx_known && s->cnt) {
        char path[PATH_LEN];
        hist_path(slot, "bin", path);
        FILE *f = fopen(path, "rb");
        uint8_t *buf = heap_caps_malloc(REC_MAX, MALLOC_CAP_SPIRAM);
        history_message_t *m = heap_caps_malloc(sizeof(*m), MALLOC_CAP_SPIRAM);
        if (!f || !buf || !m) rc = -1;
        s->rx_len = 0;
        for (uint32_t i = s->cnt; rc == 0 && i-- > 0;) {
            uint32_t rl = rec_read(f, s->off[i], s->end, buf);
            if (!rl) { rc = -1; break; }
            bool v3 = false;
            size_t n = 0;
            uint8_t *pt = history_open_record(buf, (uint16_t)rl, s->n - s->cnt + i, slot, k.legacy, k.v3, &v3, &n);
            if (!pt || !v3 || !history_unpack(pt, n, true, m)) continue;
            if (m->direction != HISTORY_DIR_RECEIVED || !m->relay_id_len) continue;
            s->rx_len = m->relay_id_len;
            memcpy(s->rx_id, m->relay_id, HISTORY_RELAY_ID_MAX);
            s->rx_no = m->relay_no;
            break;
        }
        if (f) fclose(f);
        if (buf) {
            sodium_memzero(buf, REC_MAX);
            heap_caps_free(buf);
        }
        if (m) {
            sodium_memzero(m, sizeof(*m));
            heap_caps_free(m);
        }
        s->rx_known = rc == 0;
    }
    if (rc == 0) rc = s->rx_len == len && memcmp(s->rx_id, id, len) == 0 && no <= s->rx_no;
    sd_unlock();
    keys_wipe(&k);
    return rc;
}

/* ============================================================
 * Load Recent: Read and decrypt the last N messages from file.
 * Delivery status reconstructed from the header's delivered mark.
 *
 * Session 40a: Crypto separated from the storage lock.
 *   Pass 1: sd_lock -> header + the raw records -> sd_unlock
 *   CPU:    decrypt, parse (no lock)
 * ============================================================ */
esp_err_t smp_history_load_recent(uint8_t slot, history_message_t *out,
                                   int count, int *loaded)
{
    if (!out || !loaded || count <= 0) return ESP_ERR_INVALID_ARG;
    if (count > HISTORY_MAX_LOAD) count = HISTORY_MAX_LOAD;
    *loaded = 0;

    keys_t k;
    hist_slot_t *s = NULL;
    esp_err_t err = slot_begin(slot, false, &k, &s);
    if (err != ESP_OK) return err;
    uint32_t want = !s->ready ? 0 : s->cnt < (uint32_t)count ? s->cnt : (uint32_t)count;
    if (want == 0) {
        sd_unlock();
        keys_wipe(&k);
        return ESP_OK;  /* No history yet -- not an error */
    }
    uint32_t first = s->n - want;
    uint32_t off[HISTORY_MAX_LOAD];
    memcpy(off, &s->off[s->cnt - want], want * sizeof(off[0]));
    uint32_t len = s->end - off[0];
    uint8_t *raw = heap_caps_malloc(len, MALLOC_CAP_SPIRAM);
    char path[PATH_LEN];
    hist_path(slot, "bin", path);
    history_header_t h;
    FILE *f = raw ? fopen(path, "rb") : NULL;
    bool head = f && header_read(f, &h);
    bool ok = head && fseek(f, (long)off[0], SEEK_SET) == 0 && fread(raw, 1, len, f) == len;
    if (f) fclose(f);
    if (raw && !ok) {
        /* one by one: a sector that does not read costs its message only.
         * The line it gets below stands until the file was moved. */
        slot_failed(slot);
        memset(raw, 0, len);
        for (uint32_t i = 0; head && i < want; i++) {
            uint32_t n = (i + 1 < want ? off[i + 1] : s->end) - off[i];
            f = fopen(path, "rb");
            if (f && fseek(f, (long)off[i], SEEK_SET) == 0 && fread(raw + (off[i] - off[0]), 1, n, f) == n) ok = true;
            else memset(raw + (off[i] - off[0]), 0, n);
            if (f) fclose(f);
        }
    }
    sd_unlock();
    /* ---- End Pass 1 ---- */

    if (!ok) {
        ESP_LOGE(TAG, "History of slot %u not read", slot);
        if (raw) heap_caps_free(raw);
        keys_wipe(&k);
        return raw ? ESP_FAIL : ESP_ERR_NO_MEM;
    }

    int n_bad = 0;
    int64_t last_ts = 0;
    for (uint32_t i = 0; i < want; i++) {
        uint32_t idx = first + i;
        uint8_t *rec = raw + (off[i] - off[0]);
        uint16_t rl = (uint16_t)(((uint16_t)rec[0] << 8) | rec[1]);
        bool is_v3 = false;
        size_t pt_len = 0;
        uint8_t *pt = rl < LEGACY_REC_OVERHEAD ? NULL :
                      history_open_record(rec, rl, idx, slot, k.legacy, k.have_salt ? k.v3 : NULL, &is_v3, &pt_len);
        history_message_t *m = &out[*loaded];
        /* v3 records and v2 files carry delivery_status; v1 files do not */
        if (!pt || !history_unpack(pt, pt_len, is_v3 || h.version >= 0x02, m)) {
            /* it was a message: a line stands for it */
            ESP_LOGE(TAG, "Record %lu of slot %u not readable", (unsigned long)idx, slot);
            memset(m, 0, sizeof(*m));
            m->direction = HISTORY_DIR_RECEIVED;
            m->timestamp = last_ts;
            m->flags = HISTORY_FLAG_INFO | HISTORY_FLAG_INFO_REC;
            m->text[0] = 'X';       /* SG_INFO_MSG_DAMAGED */
            m->text_len = 1;
            n_bad++;
            (*loaded)++;
            continue;
        }

        /* removed on this device: never shown again */
        if (m->flags & HISTORY_FLAG_REMOVED) {
            sodium_memzero(m, sizeof(*m));
            continue;
        }

        /* High-water mark: upgrade sent(0) to delivered(1).
         * Never override FAILED(2) or PENDING(3). */
        if (m->direction == HISTORY_DIR_SENT && is_delivered(&h, idx) && m->delivery_status < 2) {
            m->delivery_status = 1;
        }
        last_ts = m->timestamp;
        (*loaded)++;
    }

    /* ---- Cleanup: the buffer now holds plaintext ---- */
    sodium_memzero(raw, len);
    heap_caps_free(raw);
    keys_wipe(&k);
    ESP_LOGI(TAG, "Loaded %d messages from slot %u (%d not readable)", *loaded, slot, n_bad);
    return ESP_OK;
}

/* ============================================================
 * Get Counts: Read header without loading messages
 * ============================================================ */
esp_err_t smp_history_get_counts(uint8_t slot, uint16_t *total, uint16_t *unread)
{
    if (!s_initialized) return ESP_ERR_INVALID_STATE;
    if (slot >= HISTORY_MAX_SLOTS) return ESP_ERR_INVALID_ARG;

    if (total) *total = 0;
    if (unread) *unread = 0;

    /* A file in a slot whose contact was just created is not this contact's */
    if (s_new_contact[slot]) return ESP_OK;

    char path[PATH_LEN];
    hist_path(slot, "bin", path);

    if (!sd_lock()) {
        ESP_LOGE(TAG, "storage lock timeout (get_counts slot %u)", slot);
        return ESP_ERR_TIMEOUT;
    }
    history_header_t h;
    esp_err_t err = ESP_OK;
    FILE *f = fopen(path, "rb");
    if (f) {
        if (!header_read(f, &h)) {
            err = ESP_FAIL;
        } else {
            /* the records count, once they were walked */
            const hist_slot_t *s = s_slot[slot];
            if (total) *total = s && s->ready ? count16(s->n) : h.msg_count;
            if (unread) *unread = h.unread_count;
        }
        fclose(f);
    }
    sd_unlock();
    return err;
}

/* ============================================================
 * Header update helper: read, modify, write back (one sector)
 * ============================================================ */
typedef bool (*header_update_fn)(history_header_t *h, uint32_t arg);

static esp_err_t history_update_header(uint8_t slot, header_update_fn fn, uint32_t arg)
{
    keys_t k;
    hist_slot_t *s = NULL;
    esp_err_t err = slot_begin(slot, false, &k, &s);
    keys_wipe(&k);
    if (err != ESP_OK) return err;
    if (s->ready && s->n) {
        char path[PATH_LEN];
        hist_path(slot, "bin", path);
        history_header_t h;
        FILE *f = fopen(path, "r+b");
        bool ok = f && header_read(f, &h);
        if (ok && fn(&h, arg == UINT32_MAX ? s->n - 1 : arg)) ok = header_write(f, &h);
        if (f && fclose(f) != 0) ok = false;
        if (!ok) err = ESP_FAIL;
    }
    sd_unlock();
    return err;
}

static bool header_mark_read(history_header_t *h, uint32_t arg)
{
    (void)arg;
    if (h->unread_count == 0) return false;
    h->unread_count = 0;
    return true;
}

/* Phone 23c: a chat with messages and none unread is marked unread: one */
static bool header_mark_unread(history_header_t *h, uint32_t arg)
{
    (void)arg;
    if (h->unread_count != 0 || h->msg_count == 0) return false;
    h->unread_count = 1;
    return true;
}

static bool header_mark_delivered(history_header_t *h, uint32_t idx)
{
    if (is_delivered(h, idx)) return false;     // monotonic
    delivered_set(h, idx);
    if (idx == 0) h->marks |= HISTORY_MARK_FIRST;
    return true;
}

/* Mark Read: Set unread_count to 0 in file header */
static esp_err_t history_mark_read(uint8_t slot)
{
    return history_update_header(slot, header_mark_read, 0);
}

/* The delivery high-water mark up to the newest message. Only the
 * unencrypted header is modified, records are never rewritten. */
static esp_err_t history_delivered_all(uint8_t slot)
{
    return history_update_header(slot, header_mark_delivered, UINT32_MAX);
}

/* ============================================================
 * Update by chat message id (edit, delete, reaction, status)
 *
 * The record keeps its index (and so its AAD) and gets a fresh nonce; how
 * it gets into the file: rec_replace. The storage lock is taken per step
 * while the message is looked for, so other users of the card go on.
 * ============================================================ */

/* the offsets of the records before the ring, for a chat longer than it */
static uint32_t *older_offsets(uint8_t slot, const hist_slot_t *s, uint32_t n)
{
    uint32_t *t = heap_caps_malloc(n * sizeof(uint32_t), MALLOC_CAP_SPIRAM);
    char path[PATH_LEN];
    hist_path(slot, "bin", path);
    if (!t || !sd_lock()) {
        if (t) heap_caps_free(t);
        return NULL;
    }
    FILE *f = fopen(path, "rb");
    bool ok = f != NULL;
    uint32_t pos = HISTORY_HEADER_SIZE;
    for (uint32_t i = 0; ok && i < n; i++) {
        t[i] = pos;
        pos += rec_len_at(f, pos, s->end, &ok);
        if (pos == t[i]) ok = false;
    }
    if (f) fclose(f);
    sd_unlock();
    if (!ok) {
        heap_caps_free(t);
        return NULL;
    }
    return t;
}

/* a clock that is set by the network may go back by a little */
#define OWN_OLDER_S  3600

static bool older_own(const history_message_t *m, int64_t written)
{
    /* one whose own time is not known yet says nothing (Phone 38b) */
    return !sg_stamp_unset(written) && m->direction == HISTORY_DIR_SENT && !(m->flags & HISTORY_FLAG_INFO_REC) &&
           !sg_stamp_unset(m->timestamp) && m->timestamp < written - OWN_OLDER_S;
}

/* written: 0, or as smp_history_look_own */
static esp_err_t history_update_by_id(uint8_t slot, const char *msg_id, int64_t written,
                                      history_update_fn fn, void *ctx)
{
    /* msg_id NULL: the newest record */
    if ((msg_id && !msg_id[0]) || !fn) return ESP_ERR_INVALID_ARG;
    if (msg_id && strnlen(msg_id, HISTORY_MSG_ID_MAX) >= HISTORY_MSG_ID_MAX) return ESP_ERR_NOT_FOUND;

    keys_t k;
    hist_slot_t *s = NULL;
    esp_err_t err = slot_begin(slot, false, &k, &s);
    if (err != ESP_OK) return err;
    bool any = s->ready && s->n && k.have_salt;
    uint32_t n = s->n, cnt = s->cnt;
    sd_unlock();
    if (!any) {
        keys_wipe(&k);
        return ESP_ERR_NOT_FOUND;
    }

    char path[PATH_LEN];
    hist_path(slot, "bin", path);
    uint8_t *rec = heap_caps_malloc(REC_MAX, MALLOC_CAP_SPIRAM);
    history_message_t *m = heap_caps_malloc(sizeof(*m), MALLOC_CAP_SPIRAM);
    uint32_t *older = NULL;
    FILE *f = NULL;
    err = rec && m ? ESP_ERR_NOT_FOUND : ESP_ERR_NO_MEM;

    /* ---- Search backwards: newest message with this id ---- */
    for (uint32_t i = n; err == ESP_ERR_NOT_FOUND && i-- > 0;) {
        if (i + cnt < n && !older) {
            older = older_offsets(slot, s, n - cnt);
            if (!older) { err = ESP_FAIL; break; }
        }
        if (!sd_lock()) { err = ESP_ERR_TIMEOUT; break; }
        /* the contact may have been deleted meanwhile (another task) */
        bool same = s->ready && s->n == n;
        uint32_t off = !same ? 0 : i + cnt >= n ? s->off[i + cnt - n] : older[i];
        if (same && !f) f = fopen(path, "rb");
        uint32_t rl = same && f ? rec_read(f, off, s->end, rec) : 0;
        sd_unlock();
        if (!same) break;
        if (!rl) {                              /* the card, not the message */
            err = ESP_FAIL;
            slot_failed(slot);
            break;
        }

        bool is_v3 = false;
        size_t pt_len = 0;
        uint8_t *pt = history_open_record(rec, (uint16_t)rl, i, slot, NULL, k.v3, &is_v3, &pt_len);
        /* Only v3 records can carry a message id */
        bool read = pt && is_v3 && history_unpack(pt, pt_len, true, m);
        if (!read && !msg_id) break;
        if (!read) continue;
        sodium_memzero(pt, pt_len);
        if (msg_id && strcmp(m->msg_id, msg_id) != 0) {
            if (older_own(m, written)) break;
            continue;
        }

        /* Found */
        err = ESP_OK;
        if (!fn(m, ctx)) break;
        size_t new_pt_len = 0, new_len = 0;
        uint8_t *new_pt = history_pack(m, pt_len, &new_pt_len);
        uint8_t *new_rec = new_pt ? history_seal(k.v3, i, new_pt, new_pt_len, &new_len) : NULL;
        if (new_pt) { sodium_memzero(new_pt, new_pt_len); free(new_pt); }
        if (!new_rec) { err = ESP_ERR_NO_MEM; break; }
        if (!sd_lock()) {
            err = ESP_ERR_TIMEOUT;
        } else {
            fclose(f);
            f = NULL;
            if (!s->ready || s->n != n) {
                err = ESP_FAIL;
            } else {
                if (!rec_replace(slot, &k, s, off, rl, new_rec, (uint32_t)new_len)) {
                    err = ESP_FAIL;
                    slot_failed(slot);
                }
            }
            if (!msg_id) s->rx_known = false;       /* it may name another message of the relay now */
            sd_unlock();
        }
        free(new_rec);
        if (err == ESP_OK) {
            ESP_LOGI(TAG, "Updated msg #%lu of slot %u (%lu to %u bytes)",
                     (unsigned long)i, slot, (unsigned long)rl, (unsigned)new_len);
        } else {
            ESP_LOGE(TAG, "Update of msg #%lu of slot %u failed", (unsigned long)i, slot);
        }
    }
    if (f && sd_lock()) { fclose(f); sd_unlock(); }

    keys_wipe(&k);
    if (rec) { sodium_memzero(rec, REC_MAX); heap_caps_free(rec); }
    if (m) { sodium_memzero(m, sizeof(*m)); heap_caps_free(m); }
    if (older) heap_caps_free(older);
    return err;
}

esp_err_t smp_history_walk(uint8_t slot, history_walk_t *w, int max, bool (*fn)(const history_message_t *m, void *ctx), void *ctx)
{
    keys_t k;
    hist_slot_t *s = NULL;
    esp_err_t err = slot_begin(slot, false, &k, &s);
    if (err != ESP_OK) return err;
    char path[PATH_LEN];
    hist_path(slot, "bin", path);
    bool any = s->ready && s->n && k.have_salt;
    uint8_t *rec = any ? heap_caps_malloc(REC_MAX, MALLOC_CAP_SPIRAM) : NULL;
    history_message_t *m = any ? heap_caps_malloc(sizeof(*m), MALLOC_CAP_SPIRAM) : NULL;
    FILE *f = rec && m ? fopen(path, "rb") : NULL;
    if (any && !f) err = rec && m ? ESP_FAIL : ESP_ERR_NO_MEM;
    if (f && (!w->off || w->n != s->n || w->end != s->end)) {
        /* the first call, or the chat changed meanwhile: to its place again */
        bool io = true;
        w->off = HISTORY_HEADER_SIZE;
        for (uint32_t i = 0; io && i < w->idx && i < s->n; i++) w->off += rec_len_at(f, w->off, s->end, &io);
        w->n = s->n;
        w->end = s->end;
        if (!io) err = ESP_FAIL;
    }
    for (; f && err == ESP_OK && max > 0 && w->idx < s->n; max--) {
        uint32_t rl = rec_read(f, w->off, s->end, rec);
        if (!rl) {
            err = ESP_FAIL;
            break;
        }
        bool v3 = false;
        size_t n = 0;
        uint8_t *pt = history_open_record(rec, (uint16_t)rl, w->idx, slot, k.legacy, k.v3, &v3, &n);
        if (pt && v3 && history_unpack(pt, n, true, m) && !fn(m, ctx)) {
            err = ESP_ERR_INVALID_STATE;
            break;
        }
        w->off += rl;
        w->idx++;
    }
    if (err == ESP_OK && (!any || w->idx >= s->n)) err = ESP_ERR_NOT_FOUND;
    if (f) fclose(f);
    sd_unlock();
    keys_wipe(&k);
    if (rec) { sodium_memzero(rec, REC_MAX); heap_caps_free(rec); }
    if (m) { sodium_memzero(m, sizeof(*m)); heap_caps_free(m); }
    return err;
}

/* What was set aside cannot be read here: it goes when a message is to be
 * deleted that is not in the chat, it may be in there */
static void aside_gone(uint8_t slot)
{
    char old[PATH_LEN];
    hist_path(slot, "old", old);
    if (!smp_storage_sd_available() || !sd_lock()) return;
    if (sg_cardfile_is(old, NULL) == 1 && sg_cardfile_destroy(old))
        ESP_LOGW(TAG, "Slot %u: the damaged part of the history removed for a deletion", slot);
    sd_unlock();
}

/* ============================================================
 * Delete: Remove the history file and the contact salt of a slot
 * ============================================================ */
static esp_err_t history_delete(uint8_t slot)
{
    if (slot >= HISTORY_MAX_SLOTS) return ESP_ERR_INVALID_ARG;
    bool ok = false;
    if (sd_lock()) {
        ok = history_files_gone(slot);
        sd_unlock();
    }
    /* another salt, not only none: the chat's file may be on a card that is
     * not in the device now. With no salt here it would prove its own again
     * (salt_from_file) and the chat would be back with that card; with
     * another one it goes at the first look, as a former contact's. */
    char key[16];
    uint8_t salt[HISTORY_SALT_LEN];
    history_salt_key(slot, key, sizeof(key));
    if (sg_entropy_fill(salt, sizeof(salt)) != SG_ENTROPY_OK ||
        smp_storage_save_blob_sync(key, salt, sizeof(salt)) != ESP_OK) ok = false;
    sodium_memzero(salt, sizeof(salt));
    if (ok) ESP_LOGI(TAG, "Deleted history for slot %u", slot);
    else ESP_LOGE(TAG, "History of slot %u not deleted as a whole", slot);
    return ok ? ESP_OK : ESP_FAIL;
}

/* ============================================================
 * Chat summaries (simplego_core.h, CHAT LIST)
 *
 * One record per slot in PSRAM, NULL until sg_chat_summaries_load(). The
 * App Task writes them through the public functions below (store, read,
 * receipt, change, delete); the UI copies them under s_sum_lock.
 * ============================================================ */

static sg_chat_summary_t *s_sum;
static bool s_sum_read;         /* read since the history engine started */
static SemaphoreHandle_t s_sum_lock;
static StaticSemaphore_t s_sum_lock_buf;

static sg_preview_filter_t s_preview_filter;

void sg_history_set_preview_filter(sg_preview_filter_t filter)
{
    s_preview_filter = filter;
}

/* The message on one line, cut at a UTF-8 character */
static void sum_preview(char *dst, const history_message_t *m)
{
    size_t n = 0;
    if (!(m->flags & HISTORY_FLAG_DELETED)) {
        size_t len = strnlen(m->text, sizeof(m->text));
        if (m->text_len < len) len = m->text_len;
        /* the whole text goes to the device's filter: cut first, a
         * secret's markup could be lost and the secret shown */
        if (s_preview_filter && s_preview_filter(m->flags, m->text, len, dst, SG_CHAT_PREVIEW_MAX)) return;
        for (size_t i = 0; i < len && n < SG_CHAT_PREVIEW_MAX - 1; i++) {
            char c = m->text[i];
            dst[n++] = (c == '\n' || c == '\r' || c == '\t') ? ' ' : c;
        }
        /* do not end inside a multi-byte character */
        if (n == SG_CHAT_PREVIEW_MAX - 1 && len > n) {
            while (n > 0 && ((uint8_t)dst[n] & 0xC0) == 0x80) n--;
        }
    }
    dst[n] = '\0';
}

static void sum_set_last(sg_chat_summary_t *s, const history_message_t *m)
{
    s->timestamp = sg_stamp_unset(m->timestamp) ? 0 : m->timestamp;     /* Phone 38b: never 1970 */
    s->flags = m->flags;
    s->delivery_status = m->delivery_status;
    s->outgoing = m->direction == HISTORY_DIR_SENT;
    sum_preview(s->preview, m);
}

/* Read slot's counts and last record from the SD card (App Task, main task) */
static void sum_refresh(uint8_t slot)
{
    if (!s_sum || slot >= HISTORY_MAX_SLOTS) return;
    sg_chat_summary_t n = {0};
    uint16_t total = 0, unread = 0;
    /* the last message shown: a few, as the last ones may be removed. Read
     * before the counts: the first look puts them right (Phone 38) */
    enum { SUM_LOOK = 4 };
    history_message_t *m = heap_caps_calloc(SUM_LOOK, sizeof(*m), MALLOC_CAP_SPIRAM);
    int loaded = 0;
    if (m && smp_history_load_recent(slot, m, SUM_LOOK, &loaded) == ESP_OK && loaded > 0) {
        sum_set_last(&n, &m[loaded - 1]);
    }
    if (m) {
        sodium_memzero(m, SUM_LOOK * sizeof(*m));
        heap_caps_free(m);
    }
    if (smp_history_get_counts(slot, &total, &unread) == ESP_OK && total > 0) {
        n.total = total;
        n.unread = unread;
    } else {
        sodium_memzero(&n, sizeof(n));
    }
    xSemaphoreTake(s_sum_lock, portMAX_DELAY);
    s_sum[slot] = n;
    xSemaphoreGive(s_sum_lock);
    sodium_memzero(&n, sizeof(n));
}

void sg_chat_summaries_load(void)
{
    if (s_sum) return;
    if (!s_sum_lock) s_sum_lock = xSemaphoreCreateMutexStatic(&s_sum_lock_buf);
    s_sum = heap_caps_calloc(HISTORY_MAX_SLOTS, sizeof(sg_chat_summary_t), MALLOC_CAP_SPIRAM);
    if (!s_sum) {
        ESP_LOGE(TAG, "chat summaries: no memory");
        return;
    }
    /* Phone 15c: the history engine starts here, on the task that later
     * runs the App Task's loop, so the summaries are there before the
     * device builds its chat list; without it (no card, no key) the App
     * Task tries again (smp_tasks.c app_init_run) */
    if (smp_storage_sd_available() && smp_history_init() == ESP_OK) {
        /* Phone 18s: disappearing messages that were due while the device
         * was off or asleep go before the chat list and the vault show */
        sg_timed_boot_run();
        smp_history_summaries_reload();
    }
}

bool smp_history_summaries_read(void)
{
    return s_sum_read;
}

bool smp_history_summaries_reload(void)
{
    if (!s_sum || !s_initialized || !smp_storage_sd_available()) return false;
    int64_t t0 = esp_timer_get_time();
    int n = 0;
    for (int i = 0; i < HISTORY_MAX_SLOTS && i < SG_MAX_CONTACTS; i++) {
        if (!sg_contact_is_active(i)) continue;
        sum_refresh((uint8_t)i);
        n++;
    }
    s_sum_read = true;
    ESP_LOGI(TAG, "chat summaries of %d contact(s) loaded in %lld ms", n,
             (long long)((esp_timer_get_time() - t0) / 1000));
    return true;
}

bool sg_chat_summary(int idx, sg_chat_summary_t *out)
{
    if (!s_sum || !out || idx < 0 || idx >= HISTORY_MAX_SLOTS) return false;
    xSemaphoreTake(s_sum_lock, portMAX_DELAY);
    *out = s_sum[idx];
    xSemaphoreGive(s_sum_lock);
    return out->total > 0;
}

esp_err_t smp_history_append(uint8_t slot, const history_message_t *msg)
{
    esp_err_t err = history_append(slot, msg);
    if (err == ESP_OK && s_sum && slot < HISTORY_MAX_SLOTS) {
        xSemaphoreTake(s_sum_lock, portMAX_DELAY);
        sg_chat_summary_t *s = &s_sum[slot];
        sum_set_last(s, msg);
        if (s->total < UINT16_MAX) s->total++;
        if (msg->direction == HISTORY_DIR_RECEIVED && s->unread < UINT16_MAX) s->unread++;
        xSemaphoreGive(s_sum_lock);
    }
    return err;
}

esp_err_t smp_history_mark_read(uint8_t slot)
{
    esp_err_t err = history_mark_read(slot);
    if (err == ESP_OK && s_sum && slot < HISTORY_MAX_SLOTS) {
        xSemaphoreTake(s_sum_lock, portMAX_DELAY);
        s_sum[slot].unread = 0;
        xSemaphoreGive(s_sum_lock);
    }
    return err;
}

/* Phone 23c: only the file's header changes, as with mark_read, so the
 * badge comes back after a restart too */
esp_err_t smp_history_mark_unread(uint8_t slot)
{
    if (!s_initialized) return ESP_ERR_INVALID_STATE;
    if (slot >= HISTORY_MAX_SLOTS) return ESP_ERR_INVALID_ARG;
    esp_err_t err = history_update_header(slot, header_mark_unread, 0);
    if (err == ESP_OK && s_sum) {
        xSemaphoreTake(s_sum_lock, portMAX_DELAY);
        if (s_sum[slot].total > 0 && s_sum[slot].unread == 0) s_sum[slot].unread = 1;
        xSemaphoreGive(s_sum_lock);
    }
    return err;
}

esp_err_t smp_history_delivered_all(uint8_t slot)
{
    esp_err_t err = history_delivered_all(slot);
    if (err == ESP_OK && s_sum && slot < HISTORY_MAX_SLOTS) {
        xSemaphoreTake(s_sum_lock, portMAX_DELAY);
        sg_chat_summary_t *s = &s_sum[slot];
        if (s->outgoing && s->total > 0 && s->delivery_status == HISTORY_STATUS_SENT) {
            s->delivery_status = HISTORY_STATUS_DELIVERED;
        }
        xSemaphoreGive(s_sum_lock);
    }
    return err;
}

esp_err_t smp_history_look_own(uint8_t slot, const char *msg_id, int64_t written, history_update_fn fn, void *ctx)
{
    return history_update_by_id(slot, msg_id, written, fn, ctx);
}

esp_err_t smp_history_update_by_id(uint8_t slot, const char *msg_id,
                                   history_update_fn fn, void *ctx)
{
    esp_err_t err = history_update_by_id(slot, msg_id, 0, fn, ctx);
    if (err == ESP_OK) sum_refresh(slot);      /* it may have been the last one */
    return err;
}

esp_err_t smp_history_update_last(uint8_t slot, history_update_fn fn, void *ctx)
{
    esp_err_t err = history_update_by_id(slot, NULL, 0, fn, ctx);
    if (err == ESP_OK) sum_refresh(slot);
    return err;
}

esp_err_t smp_history_remove_by_id(uint8_t slot, const char *msg_id,
                                   history_update_fn fn, void *ctx)
{
    esp_err_t err = smp_history_update_by_id(slot, msg_id, fn, ctx);
    if (err == ESP_ERR_NOT_FOUND && slot < HISTORY_MAX_SLOTS) aside_gone(slot);
    return err;
}

esp_err_t smp_history_delete(uint8_t slot)
{
    esp_err_t err = history_delete(slot);
    if (s_sum && slot < HISTORY_MAX_SLOTS) {
        xSemaphoreTake(s_sum_lock, portMAX_DELAY);
        memset(&s_sum[slot], 0, sizeof(s_sum[slot]));
        xSemaphoreGive(s_sum_lock);
    }
    return err;
}
