/**
 * SimpleGo - smp_contact_store.c
 * The stored contact list (smp_contacts.h): one record per contact
 * ("cnt_00" to "cnt_7f") and, since Phone 38, a map of the slots in use
 * ("cnt_map"). Moved here from smp_contacts.c, so that the host tests run it.
 *
 * What cannot be read is not empty: a contact whose record does not read
 * stays in the list as "cannot be read now". Its record is neither
 * overwritten nor deleted, its slot is not given away, and its queue is not
 * subscribed, so the relay keeps its messages. The map says so also for a
 * record that NVS dropped because of a wrong checksum ("not found").
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#include "smp_contacts.h"
#include "smp_types.h"
#include <string.h>
#include <stdio.h>
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "sodium.h"
#include "nvs.h"            // ESP_ERR_NVS_NOT_FOUND
#include "reply_queue.h"
#include "xftp_rx.h"
#include "smp_storage.h"
#include "smp_ratchet.h"
#include "smp_outbox.h"
#include "smp_chat_local.h"
#include "smp_history.h"
#include "sg_transport_core.h"
#include "smp_timed.h"
extern void smp_clear_42d(int idx);

static const char *TAG = "SMP_CONT";

// ============== Session 33: PSRAM Init ==============

bool contacts_init_psram(void) {
    if (contacts_db.contacts) {
        ESP_LOGW(TAG, "Contacts array already allocated");
        return true;
    }

    contacts_db.contacts = (contact_t *)heap_caps_calloc(
        MAX_CONTACTS, sizeof(contact_t), MALLOC_CAP_SPIRAM);

    if (!contacts_db.contacts) {
        ESP_LOGE(TAG, "Failed to allocate contacts array in PSRAM! (%zu bytes)",
                 MAX_CONTACTS * sizeof(contact_t));
        return false;
    }

    contacts_db.num_contacts = 0;
    ESP_LOGI(TAG, "Contacts array allocated: %d slots, %zu bytes in PSRAM",
             MAX_CONTACTS, MAX_CONTACTS * sizeof(contact_t));
    return true;
}

// ============== The map of the slots in use, and what does not read ==============

typedef struct { uint8_t b[(MAX_CONTACTS + 7) / 8]; } slots_t;
static bool in(const slots_t *m, int i) { return (m->b[i / 8] >> (i % 8)) & 1; }
static void put(slots_t *m, int i, bool on)
{
    if (on) m->b[i / 8] |= (uint8_t)(1u << (i % 8));
    else m->b[i / 8] &= (uint8_t)~(1u << (i % 8));
}

#define MAP_KEY "cnt_map"
#define DEL_KEY "del_map"
static slots_t s_unread;            /* contacts that are there and cannot be read now */
static slots_t s_map;               /* as it is stored */
static bool s_map_stored;
static bool s_down;                 /* nothing at all could be read */

bool contacts_store_down(void) { return s_down; }

bool contact_unreadable(int idx)
{
    return idx >= 0 && idx < MAX_CONTACTS && in(&s_unread, idx);
}

int contacts_unreadable(void)
{
    int n = 0;
    for (int i = 0; i < MAX_CONTACTS; i++) n += in(&s_unread, i);
    return n;
}

void contact_set_unreadable(int idx)
{
    if (idx < 0 || idx >= MAX_CONTACTS || !contacts_db.contacts) return;
    if (contacts_db.contacts[idx].active && contacts_db.num_contacts > 0) contacts_db.num_contacts--;
    sodium_memzero(&contacts_db.contacts[idx], sizeof(contact_t));
    put(&s_unread, idx, true);
    ESP_LOGE(TAG, "Contact [%d] cannot be read now: it stays as it is", idx);
}

bool contact_slot_free(int idx)
{
    return idx >= 0 && idx < MAX_CONTACTS && contacts_db.contacts && !contacts_db.contacts[idx].active &&
           !contact_unreadable(idx) && !contact_slot_dying(idx);
}

static void map_save(void)
{
    slots_t now = s_unread;
    for (int i = 0; i < MAX_CONTACTS; i++) if (contacts_db.contacts[i].active) put(&now, i, true);
    if (s_map_stored && memcmp(&now, &s_map, sizeof(now)) == 0) return;
    s_map_stored = smp_storage_save_blob_sync(MAP_KEY, &now, sizeof(now)) == ESP_OK;
    s_map = now;
}

/* Something of a contact beside its own record. Deleting a contact takes
 * that away, too, so a contact an older firmware deleted (which knows no
 * map) has left nothing. */
static bool traces(int idx)
{
    static const char *const of[] = { "peer_%02x", "rq_%02x", "hand_%02x", "hsr_%02x", "hs_%02x", "rat_%02u" };
    char key[16];
    for (size_t k = 0; k < sizeof(of) / sizeof(of[0]); k++) {
        snprintf(key, sizeof(key), of[k], (unsigned)idx);
        if (smp_storage_exists(key)) return true;
    }
    return false;
}

// ============== NVS Functions ==============

bool load_contacts_from_nvs(void) {
    if (!contacts_db.contacts) {
        ESP_LOGE(TAG, "NVS Load: contacts array not allocated!");
        return false;
    }

    // Reset
    memset(contacts_db.contacts, 0, MAX_CONTACTS * sizeof(contact_t));
    contacts_db.num_contacts = 0;
    memset(&s_unread, 0, sizeof(s_unread));
    slots_t map, dying;
    size_t n = 0;
    s_map_stored = smp_storage_load_blob(MAP_KEY, &map, sizeof(map), &n) == ESP_OK && n == sizeof(map);
    if (!s_map_stored) memset(&map, 0, sizeof(map));
    s_map = map;
    if (smp_storage_load_blob(DEL_KEY, &dying, sizeof(dying), &n) != ESP_OK || n != sizeof(dying)) memset(&dying, 0, sizeof(dying));

    // Session 33: per-contact keys ("cnt_00" to "cnt_7f"); Phone 15:
    // records of the open profile (smp_storage.h)
    int failed = 0;
    s_down = false;
    bool found_any = false;
    for (int i = 0; i < MAX_CONTACTS; i++) {
        char key[16];
        snprintf(key, sizeof(key), "cnt_%02x", i);

        size_t required_size = 0;
        esp_err_t err = smp_storage_load_blob(key, &contacts_db.contacts[i], sizeof(contact_t),
                                              &required_size);
        /* Phone 18s: a record from before strip_override loads as
         * INHERIT (the rest of the struct is zero from the memset) */
        bool size_ok = required_size == sizeof(contact_t) || required_size == CONTACT_V1_SIZE;
        if (err == ESP_OK && required_size == CONTACT_V1_SIZE) contacts_db.contacts[i].strip_override = 0;
        if (contacts_db.contacts[i].strip_override > 2) contacts_db.contacts[i].strip_override = 0;
        if (err == ESP_OK && size_ok &&
            contacts_db.contacts[i].active) {
            contacts_db.num_contacts++;
            found_any = true;
            /* a step of its ratchet stopped half way and does not read: with
             * the records alone the contact would go on from before it */
            if (!ratchet_journal_reads((uint8_t)i)) {
                contact_set_unreadable(i);
                continue;
            }
            ESP_LOGI(TAG, "NVS: Loaded [%d] (rcvId prefix: %02x%02x%02x%02x)",
                     i,
                     contacts_db.contacts[i].recipient_id[0],
                     contacts_db.contacts[i].recipient_id[1],
                     contacts_db.contacts[i].recipient_id[2],
                     contacts_db.contacts[i].recipient_id[3]);
        } else {
            sodium_memzero(&contacts_db.contacts[i], sizeof(contact_t));
            if (err == ESP_ERR_INVALID_STATE) return false;     /* no profile is open */
            if (err != ESP_ERR_NVS_NOT_FOUND) failed++;
            /* there and not readable, or there once and dropped by NVS */
            if (err != ESP_ERR_NVS_NOT_FOUND || (in(&map, i) && !in(&dying, i) && traces(i))) contact_set_unreadable(i);
        }
    }
    if (failed == MAX_CONTACTS) {
        /* not 128 contacts that do not read: the storage does not answer */
        s_down = true;
        ESP_LOGE(TAG, "NVS: nothing can be read");
        return false;
    }
    map_save();

    if (found_any) {
        ESP_LOGI(TAG, "NVS: Loaded %d contact(s)!", contacts_db.num_contacts);
        return true;
    }

    ESP_LOGI(TAG, "NVS: No saved contacts found");
    return false;
}

bool save_contacts_to_nvs(void) {
    if (!contacts_db.contacts) {
        ESP_LOGE(TAG, "NVS Save: contacts array not allocated!");
        return false;
    }

    // Session 33: Save each active contact individually
    int saved = 0;
    bool ok = true;
    for (int i = 0; i < MAX_CONTACTS; i++) {
        char key[16];
        snprintf(key, sizeof(key), "cnt_%02x", i);

        if (contacts_db.contacts[i].active) {
            esp_err_t err = smp_storage_save_blob(key, &contacts_db.contacts[i], sizeof(contact_t));
            if (err != ESP_OK) {
                ESP_LOGE(TAG, "NVS: Failed to save '%s': %s", key, esp_err_to_name(err));
                ok = false;
            } else {
                saved++;
            }
        } else if (contact_unreadable(i)) {
            continue;       /* Phone 38: it is there, nobody removed it */
        } else if (smp_storage_exists(key)) {
            // Erase key if contact was removed
            smp_storage_delete(key);
        }
    }
    map_save();

    if (ok) {
        ESP_LOGI(TAG, "NVS: %d contacts saved (per-contact keys)", saved);
        return true;
    }

    ESP_LOGE(TAG, "NVS: Commit failed");
    return false;
}

// Session 33: Save a single contact (faster than saving all)
bool save_contact_single(int idx) {
    if (!contacts_db.contacts || idx < 0 || idx >= MAX_CONTACTS) {
        return false;
    }

    char key[16];
    snprintf(key, sizeof(key), "cnt_%02x", idx);

    esp_err_t err = ESP_OK;
    if (contacts_db.contacts[idx].active) {
        err = smp_storage_save_blob(key, &contacts_db.contacts[idx], sizeof(contact_t));
    } else if (contact_unreadable(idx)) {
        return false;
    } else {
        smp_storage_delete(key);
    }

    if (err == ESP_OK) {
        map_save();
        ESP_LOGI(TAG, "NVS: Contact [%d] saved (%zu bytes)", idx, sizeof(contact_t));
        return true;
    }
    return false;
}

// Phone 02a: the one place that removes every local trace of a contact
// slot. NVS key formats must match their writers: the ratchet uses
// "rat_%02u" (decimal, smp_ratchet.c), all other keys use "%02x". The
// delete paths used "rat_%02x", which for slots 10-127 left the ratchet
// secrets in NVS and could erase another contact's ratchet (slot 0x10
// erased "rat_10", the key of slot 10). Needs an internal-RAM stack
// (App Task or LVGL task) for the NVS writes.
/* Phone 38: contacts whose local state still has to go. In RAM, so that
 * nobody new comes into the slot before, and in the record "del_map", so
 * that a power cut leaves nothing of them behind. */
enum { DYING_NO, DYING_READY, DYING_SOON };     /* SOON: still being taken out of contacts_db */
static volatile uint8_t s_dying[MAX_CONTACTS];
static bool s_del_unread;       /* the record is there and does not read: it stays for the next start */

static bool del_save(void)
{
    if (s_del_unread) return false;
    uint8_t map[(MAX_CONTACTS + 7) / 8] = { 0 };
    bool any = false;
    for (int i = 0; i < MAX_CONTACTS; i++) {
        if (!s_dying[i]) continue;
        map[i / 8] |= (uint8_t)(1u << (i % 8));
        any = true;
    }
    if (!any) return !smp_storage_exists(DEL_KEY) || smp_storage_delete(DEL_KEY) == ESP_OK;
    return smp_storage_save_blob_sync(DEL_KEY, map, sizeof(map)) == ESP_OK;
}

bool contact_slot_dying(int idx)
{
    return idx >= 0 && idx < MAX_CONTACTS && s_dying[idx];
}

void contact_delete_later(int idx)
{
    if (idx < 0 || idx >= MAX_CONTACTS || !contacts_db.contacts) return;
    s_dying[idx] = DYING_SOON;
    put(&s_unread, idx, false);         /* the user wants it gone, readable or not */
    if (!del_save()) ESP_LOGW(TAG, "Slot [%d]: its deletion is not on record", idx);
    sodium_memzero(&contacts_db.contacts[idx], sizeof(contact_t));
    s_dying[idx] = DYING_READY;
}

void contact_delete_pending(void)
{
    bool any = false;
    for (int i = 0; contacts_db.contacts && i < MAX_CONTACTS; i++) {
        if (s_dying[i] != DYING_READY) continue;
        /* after a start: the power went before the contact list without it
         * was stored: it is still there, whole */
        if (!contacts_db.contacts[i].active && !contact_unreadable(i)) {
            /* Phone 38b: first what waited for it, with the slot still taken:
             * the next contact here must not get it. Not all gone: again
             * with the next turn */
            if (!outbox_delete(i)) continue;
            contact_delete_local_state(i);
        }
        any = true;
        s_dying[i] = DYING_NO;
    }
    if (any) del_save();
}

void contact_delete_load(void)
{
    uint8_t map[(MAX_CONTACTS + 7) / 8];
    size_t n = 0;
    esp_err_t err = smp_storage_load_blob(DEL_KEY, map, sizeof(map), &n);
    s_del_unread = err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND && !smp_storage_gone(DEL_KEY);
    if (err != ESP_OK || n != sizeof(map)) return;
    for (int i = 0; i < MAX_CONTACTS; i++) s_dying[i] = (map[i / 8] >> (i % 8)) & 1 ? DYING_READY : DYING_NO;
}

void contact_delete_local_state(int idx)
{
    if (idx < 0 || idx >= MAX_CONTACTS) return;
    chat_local_forget(idx);             // Phone 38: a clearing that is not finished
    timed_slot_gone(idx);
    xftp_rx_waiting_drop(idx);

    char nkey[16];
    snprintf(nkey, sizeof(nkey), "rat_%02u", (unsigned)idx);
    smp_storage_delete(nkey);

    // sndk_/sws_: the sender keys of a queue switch the peer started (smp_peer.c)
    // rks_: the last ratchet resync key hash (smp_agent.c)
    // ver_: the verified mark of the security code (smp_chat_local.c)
    // inv_: the keys of a one-time invitation we made (smp_invite.c)
    // rj_: the ratchet's journal while a step is stored (smp_ratchet.c)
    static const char *const hex_prefixes[] = {"rj_", "peer_", "hand_", "rq_", "hsr_", "inv_",
                                               "sndk_", "sws_", "rks_", "ver_"};
    for (size_t k = 0; k < sizeof(hex_prefixes) / sizeof(hex_prefixes[0]); k++) {
        snprintf(nkey, sizeof(nkey), "%s%02x", hex_prefixes[k], idx);
        smp_storage_delete(nkey);
    }

    // PQ keys as written by ratchet_save_state() (up to 5.2 KB per contact)
    static const char *const pq_suffixes[] = {
        "_act", "_ud", "_st", "_opk", "_osk", "_ppk", "_ct", "_ss"};
    for (size_t k = 0; k < sizeof(pq_suffixes) / sizeof(pq_suffixes[0]); k++) {
        snprintf(nkey, sizeof(nkey), "pq_%02x%s", idx, pq_suffixes[k]);
        smp_storage_delete(nkey);
    }

    ratchet_wipe_slot((uint8_t)idx);
    if (reply_queue_db) {
        sodium_memzero(&reply_queue_db->queues[idx], sizeof(reply_queue_t));
    }
    smp_history_delete((uint8_t)idx);   // SD file; it leaves another history salt
    snprintf(nkey, sizeof(nkey), "hs_%02x", idx);
    smp_storage_delete(nkey);
    outbox_delete(idx);                 // messages that waited for it
    smp_clear_42d(idx);                 // allow 42d re-handshake in this slot
    sg_core_slot_freed(idx);            // new isolation generation, its streams end
    ESP_LOGI(TAG, "Slot [%d]: NVS keys, ratchet, reply queue and history deleted", idx);
}
