/**
 * SimpleGo - smp_history.h
 * Encrypted Chat History on SD Card
 *
 * Per-contact AES-256-GCM encrypted, append-only message files.
 * Master key in NVS, per-contact keys derived via HKDF-SHA256 from the
 * master key and a random 16-byte salt per contact (record format v3).
 *
 * Session 37 — Auftrag von Prinzessin Mausi
 * SPDX-License-Identifier: AGPL-3.0
 */

#ifndef SMP_HISTORY_H
#define SMP_HISTORY_H

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"
#include "simplego_core.h"   // history_message_t, HISTORY_DIR_*, _STATUS_*, _FLAG_*

#define HISTORY_MAGIC_0       'S'
#define HISTORY_MAGIC_1       'G'
#define HISTORY_MAGIC_2       'H'
#define HISTORY_MAGIC_3       0x01
#define HISTORY_VERSION       0x02
#define HISTORY_HEADER_SIZE   32
#define HISTORY_MAX_LOAD      20
#define HISTORY_MAX_PAYLOAD  16000   /* Max SMP message stored on SD */
#define HISTORY_GCM_IV_LEN    12
#define HISTORY_GCM_TAG_LEN   16
#define HISTORY_MASTER_KEY_LEN 32
#define HISTORY_NVS_KEY       "hist_mk"
#define HISTORY_SALT_LEN      16      /* contact salt, NVS key "hs_XX" */
#define HISTORY_MAX_SLOTS     128
#define HISTORY_RELAY_ID_MAX  24      /* the relay's message id (Phone 38) */

// Record formats (header.rec_format and the byte after record_len)
#define HISTORY_REC_FMT_LEGACY 0x00   /* read only: slot key, derived nonce */
#define HISTORY_REC_FMT_V3     0x03   /* contact key, random nonce */

// Directions, delivery status, flags, history_message_t: simplego_core.h

/**
 * File header -- written once when chat file is created.
 * Sits at byte 0 of /sdcard/simplego/msgs/chat_XX.bin
 *
 * Delivery status tracking:
 *   last_delivered_idx = highest msg_index with confirmed delivery receipt.
 *   On load, all SENT messages with index <= last_delivered_idx get
 *   delivery_status = 1 (vv). Receipts never rewrite records; only the
 *   unencrypted header is modified.
 *
 * rec_format and salt use bytes that older firmware wrote as zero:
 *   rec_format 0x00: file holds legacy records only (older firmware).
 *   rec_format 0x03: salt holds the owning contact's salt; records
 *                    appended from now on are v3. Older records in the
 *                    same file stay legacy and stay readable.
 * A v3 file whose salt differs from the contact's salt belongs to a
 * former contact of the slot and is never shown or appended to.
 */
typedef struct __attribute__((packed)) {
    uint8_t   magic[4];              // "SGH\x01"
    uint8_t   version;               // legacy payload layout: 0x01 or 0x02
    uint8_t   slot_index;            // 0-127
    uint16_t  msg_count;             // messages in the file, a hint (Phone 38): the records
                                     // count; 65535 stands for that many or more
    uint16_t  unread_count;          // unread messages (updated on append + mark_read)
    uint16_t  last_delivered_idx;    // highest msg_index with delivery receipt (vv)
    uint8_t   rec_format;            // HISTORY_REC_FMT_LEGACY or HISTORY_REC_FMT_V3
    uint8_t   salt[HISTORY_SALT_LEN];// contact salt (v3), not secret
    uint8_t   last_delivered_hi;     // Phone 38: bits 16 to 23 of last_delivered_idx
    uint8_t   marks;                 // Phone 38: HISTORY_MARK_*
    uint8_t   reserved;              // future use, zero-filled
} history_header_t;                  // exactly 32 bytes

/* history_header_t.marks */
#define HISTORY_MARK_ZERO   0x01     /* last_delivered_idx 0 means none, unless ... */
#define HISTORY_MARK_FIRST  0x02     /* ... the first message has its receipt */

/*
 * Plaintext message structure (history_message_t, simplego_core.h): this
 * gets encrypted before writing, and is the output when loading messages.
 * Session 40a: text[] holds full message (up to HISTORY_MAX_TEXT = 16000 since Phone 27).
 * On SD, records may contain longer text (up to HISTORY_MAX_PAYLOAD).
 * UI truncation to HISTORY_DISPLAY_TEXT (512) happens in the bubble layer,
 * NOT here. Full text is preserved in the PSRAM cache for future use.
 */

/**
 * On-disk record layout, v3 (all records written since Phone 02a):
 *   uint16_t  record_len     -- total bytes of this record (big-endian)
 *   uint8_t   format         -- HISTORY_REC_FMT_V3
 *   uint8_t   iv[12]         -- random GCM nonce (sg_entropy_fill)
 *   uint8_t   ciphertext[N]  -- encrypted payload, v2 layout
 *   uint8_t   tag[16]        -- GCM auth tag
 *   record_len = 2 + 1 + 12 + N + 16
 *   key  = HKDF-SHA256(ikm = hist_mk, salt = contact salt,
 *                      info = "simplego-hist-v3-" + chip MAC)
 *   AAD  = format(1) + record index (uint32, big-endian)
 *
 * Legacy record layout (read only, never written again):
 *   uint16_t  record_len, uint8_t iv[12], ciphertext[N], tag[16]
 *   record_len = 2 + 12 + N + 16
 *   iv   = 00 slot 00 00 00 00 00 00 + record index (uint32 BE), so the
 *          byte after record_len is always 0x00
 *   key  = HKDF-SHA256(ikm = hist_mk, salt = "simplego-history",
 *                      info = "simplego-slot-XX-" + chip MAC)
 *
 * Plaintext payload (v1 files, legacy only): direction(1) + timestamp(8) + text_len(2) + text(N)
 * Plaintext payload (v2 files and all v3 records):
 *   direction(1) + delivery_status(1) + timestamp(8) + text_len(2) + text(N)
 *   [extension, v3 records since Phone 07, only when a field is set:
 *    'E' flags(1) id_len(1) msg_id(id_len) react_len(1) reactions(react_len)
 *    then, each only when set: 'T' ttl(4) delete_at(8) (Phone 18s),
 *    'Q' quote_dir(1) id_len(1) quote_id text_len(1) quote_text (Phone 23b),
 *    'R' len(1) own_reactions (Phone 23b),
 *    'I' len(1) relay_id(len - 2) no(2) (Phone 38: the relay's message a
 *    received one came in, and its place in it),
 *    'U' len(1) start(4) (Phone 38b: an own message written before the clock
 *    was set: timestamp is the running time of this start, sg_stamp.h)]
 *   ['P' zeros: padding to the end (Phone 38)]
 * Readers ignore bytes after the text they do not know, so older records
 * simply have no extension.
 *
 * A record is rewritten only by smp_history_update_by_id() (edit, delete,
 * reaction, status): with the same record index and a fresh nonce, through
 * the sealed record "hr_XX" (smp_history.c, redo_t), so a power cut leaves
 * the old or the new form.
 *
 * Other files of a slot (chat_XX.*): .jnl the bytes of a large change until
 * they are in the .bin; .old what could not be read any more; .spr and .tmp
 * only while a cut of an older firmware is put right.
 */

// --- Public API (all called from App Task ONLY) ---

/** Initialize history system. Loads or generates master key from NVS. */
esp_err_t smp_history_init(void);

/** Read the chat summaries (simplego_core.h) from the SD card if the UI
 *  asked for them and the history engine is ready. True if read. */
bool smp_history_summaries_reload(void);

/** The summaries were read since the history engine started (by
 *  sg_chat_summaries_load before the UI, or by a reload). */
bool smp_history_summaries_read(void);

/** Append one message to the history file for the given slot. ESP_OK: it is
 *  on the card and counted. Otherwise it may be there or not: ask again
 *  with smp_history_has_relay or by its id before it is stored again. */
esp_err_t smp_history_append(uint8_t slot, const history_message_t *msg);

/** Phone 38: 1 if part no of the relay's message id is in the chat already
 *  (the relay delivers a message again until it is acknowledged), 0 if
 *  not, -1 if the card did not say. Only for the message the relay
 *  delivers now. */
int smp_history_has_relay(uint8_t slot, const uint8_t *id, uint8_t len, uint16_t no);

/**
 * Load the most recent messages from a slot's history.
 * Delivery status handling:
 *   v1 files: reconstructed from header.last_delivered_idx high-water mark.
 *   v2 files: read from record, then high-water mark upgrades sent->delivered.
 * High-water mark never overrides FAILED or PENDING status.
 *
 * @param slot      Contact slot index (0-127)
 * @param out       Output array, must have space for 'count' elements
 * @param count     Max messages to load (typically HISTORY_MAX_LOAD)
 * @param loaded    Output: actual number of messages loaded
 */
esp_err_t smp_history_load_recent(uint8_t slot, history_message_t *out, int count, int *loaded);

// smp_history_get_counts: simplego_core.h

/** Mark all messages in a slot as read (sets unread_count = 0 in header). */
esp_err_t smp_history_mark_read(uint8_t slot);

/** Phone 23c: mark a chat that has messages as unread (unread_count = 1 in
 *  the file header, when it is 0). The badge shows again, after a restart
 *  too; opening the chat marks it read as before. */
esp_err_t smp_history_mark_unread(uint8_t slot);

/**
 * A delivery receipt came: every sent message up to the newest one is
 * considered "delivered" (vv). Safe to call repeatedly -- header-only
 * update, no GCM nonce reuse.
 */
esp_err_t smp_history_delivered_all(uint8_t slot);

/**
 * Change the newest message with this chat message id: fn gets the stored
 * message and changes it in place; returning false leaves the record as
 * it is. The record is rewritten with the same index and a fresh nonce.
 * Returns ESP_ERR_NOT_FOUND if no message carries the id; any other error:
 * not changed, or changed and shown after the next use (Phone 38).
 */
/** Phone 38: the chat's messages in order, at most max per call, so that a
 *  long chat holds up nothing. w: zeros at first, then as it came back; it
 *  finds its place again when the chat changed between two calls. ESP_OK:
 *  there is more, ESP_ERR_NOT_FOUND: that was the last one; anything else:
 *  ask again later. fn (storage lock held, no history call from it) returns
 *  false to be given the same message again (ESP_ERR_INVALID_STATE).
 *  Records that do not open are left out. */
typedef struct { uint32_t idx, off, n, end; } history_walk_t;
esp_err_t smp_history_walk(uint8_t slot, history_walk_t *w, int max,
                           bool (*fn)(const history_message_t *m, void *ctx), void *ctx);

typedef bool (*history_update_fn)(history_message_t *m, void *ctx);

/** smp_history_update_by_id for an own text that was written at `written`
 *  (Unix seconds; 0: its time is not sure, then the whole chat is looked
 *  through). Own texts stand in the order they were written, so the look
 *  backwards ends at one that is clearly older: a line that is not there costs
 *  a look at the newest messages, not at the whole chat (Phone 38: six seconds
 *  with 1,200 messages). */
esp_err_t smp_history_look_own(uint8_t slot, const char *msg_id, int64_t written, history_update_fn fn, void *ctx);

esp_err_t smp_history_update_by_id(uint8_t slot, const char *msg_id,
                                   history_update_fn fn, void *ctx);

/** The same for the newest record, whatever it is (Phone 38: the device's
 *  own line that counts on). */
esp_err_t smp_history_update_last(uint8_t slot, history_update_fn fn, void *ctx);

/** The same for a deletion: also what could not be read any more and was
 *  set aside goes when no message carries the id (Phone 38). */
esp_err_t smp_history_remove_by_id(uint8_t slot, const char *msg_id,
                                   history_update_fn fn, void *ctx);

/** Delete the history file and the contact salt of a slot. Called during contact delete. */
esp_err_t smp_history_delete(uint8_t slot);

/** Phone 38: while a chat is on hold every other call for it fails, so
 *  nothing new gets into a chat whose clearing is not finished. */
void smp_history_hold(uint8_t slot, bool on);

/** Phone 38 (sg_card.c): the card stopped answering: what is known of the
 *  chats' files is dropped. */
void smp_history_card_gone(void);

/** A card is there again, perhaps another one: the chats are read anew. */
void smp_history_card_back(void);

/** The card went in this run: the one in the device may be another one. */
bool smp_history_card_went(void);

/**
 * A contact was created in this slot. Safe from any task (no I/O): the
 * App Task then gives the contact a fresh salt and removes any history
 * file a former contact left in the slot.
 */
void smp_history_contact_created(uint8_t slot);

/** Handle pending smp_history_contact_created() calls. App Task only. */
void smp_history_process_pending(void);

#endif // SMP_HISTORY_H
