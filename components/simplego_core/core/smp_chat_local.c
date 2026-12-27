/**
 * SimpleGo - smp_chat_local.c
 * Phone 23c: chat functions that stay on the device (smp_chat_local.h):
 * mark a chat as unread, clear its history, the connection's security code
 * and the verified mark (Phone 33: and how many contacts have it).
 *
 * The requests are queued by any task and done by the App Task, which owns
 * the SD card, NVS and the ratchets. The security code is made as
 * simplex-chat makes it (sg_seccode.h) and handed to the UI as a result
 * the UI polls; it is never logged.
 *
 * The verified mark is the hash of the code that was verified, in NVS
 * "ver_XX". It counts only while the connection's code is still that one:
 * a new ratchet (a resync) changes the code, and the mark goes, as in
 * simplex-chat (connectionCode reset).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "smp_chat_local.h"

#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "sodium.h"

#include "simplego_core.h"
#include "sg_seccode.h"
#include "sg_filewait.h"
#include "sg_files.h"
#include "smp_history.h"
#include "smp_outbox.h"
#include "smp_ratchet.h"
#include "smp_storage.h"
#include "nvs.h"                    // ESP_ERR_NVS_NOT_FOUND
#include "smp_tasks.h"
#include "smp_timed.h"

static const char *TAG = "CHAT_LOCAL";

typedef enum { OP_UNREAD = 1, OP_CLEAR, OP_CODE, OP_VERIFY_ON, OP_VERIFY_OFF, OP_VERIFY_COUNT } op_t;

#define Q_MAX 8

static struct {
    uint8_t op;
    uint8_t slot;
} s_q[Q_MAX];
static int s_n;

/* the security code result the UI polls */
static struct {
    int slot;                       /* -1: none asked for */
    int state;                      /* 0 pending, 1 ready, -1 not available */
    bool verified;
    char digits[SG_SECCODE_DIGITS_MAX + 1];
    char text[SG_SECCODE_DIGITS_MAX + 17];
} s_code = { .slot = -1 };

static int s_verified = -1;         /* Phone 33: the last count; -1: none yet */

static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;

static bool slot_ok(int slot)
{
    return slot >= 0 && slot < SG_MAX_CONTACTS && slot < 128 && sg_contact_is_active(slot);
}

static bool push(op_t op, int slot)
{
    bool ok = true;
    portENTER_CRITICAL(&s_lock);
    bool have = false;
    for (int i = 0; i < s_n; i++) if (s_q[i].op == op && s_q[i].slot == slot) have = true;
    if (!have) {
        if (s_n < Q_MAX) {
            s_q[s_n].op = (uint8_t)op;
            s_q[s_n].slot = (uint8_t)slot;
            s_n++;
        } else {
            ok = false;
        }
    }
    portEXIT_CRITICAL(&s_lock);
    if (ok) smp_app_wake();
    return ok;
}

static bool enqueue(op_t op, int slot)
{
    return slot_ok(slot) && push(op, slot);
}

bool smp_request_mark_unread(int slot) { return enqueue(OP_UNREAD, slot); }

bool smp_request_clear_history(int slot) { return enqueue(OP_CLEAR, slot); }

bool smp_request_security_verified(int slot, bool on) { return enqueue(on ? OP_VERIFY_ON : OP_VERIFY_OFF, slot); }

bool smp_request_security_code(int slot)
{
    if (!slot_ok(slot)) return false;
    portENTER_CRITICAL(&s_lock);
    sodium_memzero(&s_code, sizeof(s_code));
    s_code.slot = slot;
    s_code.state = 0;
    portEXIT_CRITICAL(&s_lock);
    return enqueue(OP_CODE, slot);
}

bool smp_request_verified_count(void) { return push(OP_VERIFY_COUNT, 0); }

int sg_verified_count_get(void)
{
    portENTER_CRITICAL(&s_lock);
    int n = s_verified;
    portEXIT_CRITICAL(&s_lock);
    return n;
}

int sg_security_code_get(int slot, sg_security_code_t *out)
{
    int r = 0;
    portENTER_CRITICAL(&s_lock);
    if (s_code.slot == slot) {
        r = s_code.state;
        if (r == 1 && out) {
            out->verified = s_code.verified;
            memcpy(out->digits, s_code.digits, sizeof(out->digits));
            memcpy(out->text, s_code.text, sizeof(out->text));
        }
    }
    portEXIT_CRITICAL(&s_lock);
    return r;
}

void sg_security_code_drop(void)
{
    portENTER_CRITICAL(&s_lock);
    sodium_memzero(&s_code, sizeof(s_code));
    s_code.slot = -1;
    portEXIT_CRITICAL(&s_lock);
}

/* ---- on the App Task ---- */

static void ver_key(int slot, char *key, size_t cap)
{
    snprintf(key, cap, "ver_%02x", (unsigned)slot);
}

/* the hash of slot's code; false: no ratchet in memory for it */
static bool code_hash(int slot, uint8_t hash[32])
{
    uint8_t ad[112];
    bool ok = ratchet_slot_assoc((uint8_t)slot, ad) && sg_seccode_from_ad(ad, hash);
    sodium_memzero(ad, sizeof(ad));
    return ok;
}

/* the mark of slot against the hash now; a mark of another code is removed */
static bool verified_now(int slot, const uint8_t hash[32])
{
    char key[16];
    ver_key(slot, key, sizeof(key));
    uint8_t stored[32];
    size_t len = 0;
    esp_err_t err = smp_storage_load_blob(key, stored, sizeof(stored), &len);
    bool same = err == ESP_OK && len == sizeof(stored) && sodium_memcmp(stored, hash, 32) == 0;
    sodium_memzero(stored, sizeof(stored));
    if (err == ESP_OK && !same) {
        smp_storage_delete(key);
        ESP_LOGI(TAG, "contact [%d]: the connection's code changed, the verified mark is gone", slot);
    }
    return same;
}

static void code_compute(int slot)
{
    uint8_t hash[32];
    char digits[SG_SECCODE_DIGITS_MAX + 1], text[SG_SECCODE_DIGITS_MAX + 17];
    bool ok = code_hash(slot, hash) &&
              sg_seccode_format(hash, digits, sizeof(digits), text, sizeof(text)) > 0;
    bool ver = ok && verified_now(slot, hash);
    portENTER_CRITICAL(&s_lock);
    if (s_code.slot == slot) {
        if (ok) {
            memcpy(s_code.digits, digits, sizeof(digits));
            memcpy(s_code.text, text, sizeof(text));
            s_code.verified = ver;
            s_code.state = 1;
        } else {
            s_code.state = -1;
        }
    }
    portEXIT_CRITICAL(&s_lock);
    ESP_LOGI(TAG, "security code of contact [%d]: %s%s", slot, ok ? "made" : "not available",
             ok && ver ? ", verified" : "");
    sodium_memzero(hash, sizeof(hash));
    sodium_memzero(digits, sizeof(digits));
    sodium_memzero(text, sizeof(text));
}

/* the contacts whose mark fits the code they have now */
static void verified_count(void)
{
    int n = 0;
    for (int i = 0; i < SG_MAX_CONTACTS; i++) {
        if (!sg_contact_is_active(i)) continue;
        char key[16];
        ver_key(i, key, sizeof(key));
        uint8_t stored[32];
        size_t len = 0;
        bool marked = smp_storage_load_blob(key, stored, sizeof(stored), &len) == ESP_OK;
        sodium_memzero(stored, sizeof(stored));
        if (!marked) continue;      /* most have none: no ratchet switched for them */
        uint8_t hash[32];
        if (code_hash(i, hash) && verified_now(i, hash)) n++;
        sodium_memzero(hash, sizeof(hash));
    }
    portENTER_CRITICAL(&s_lock);
    s_verified = n;
    portEXIT_CRITICAL(&s_lock);
    ESP_LOGI(TAG, "verified contacts counted: %d", n);
}

static void verify_set(int slot, bool on)
{
    char key[16];
    ver_key(slot, key, sizeof(key));
    bool done = false;
    if (on) {
        uint8_t hash[32];
        if (code_hash(slot, hash)) done = smp_storage_save_blob_sync(key, hash, sizeof(hash)) == ESP_OK;
        sodium_memzero(hash, sizeof(hash));
    } else {
        smp_storage_delete(key);
        done = true;
    }
    if (done) {
        portENTER_CRITICAL(&s_lock);
        if (s_code.slot == slot && s_code.state == 1) s_code.verified = on;
        portEXIT_CRITICAL(&s_lock);
    }
    ESP_LOGI(TAG, "contact [%d]: verified mark %s%s", slot, on ? "set" : "removed", done ? "" : " FAILED");
}

/* Phone 38: "clear history" takes several steps. What is still to be done
 * for which chat is in the record "clr_map" (three maps with a bit per
 * slot), so a power cut leaves no half: the next start goes on, and a card
 * that does not take a step is asked again. Until its messages are gone a
 * chat is on hold: what a step deletes must not be newer than the clearing. */
#define CLR_KEY "clr_map"
#define CLR_AGAIN_MS 30000
enum { CLR_WAITING, CLR_CHAT, CLR_FILES, CLR_STEPS };   /* outbox and timers; messages; files only in this chat */
static uint8_t s_clr[CLR_STEPS][16];
static bool s_clr_any;
static bool s_clr_unread;       /* Phone 38: the record is there and does not read: it stays for the next start */
static int64_t s_clr_next_ms;

static bool clr_is(int step, int slot) { return s_clr[step][slot / 8] >> (slot % 8) & 1; }
static void clr_set(int step, int slot, bool on)
{
    uint8_t bit = (uint8_t)(1u << (slot % 8));
    if (on) s_clr[step][slot / 8] |= bit;
    else s_clr[step][slot / 8] &= (uint8_t)~bit;
}
static bool clr_save(void)
{
    s_clr_any = !sodium_is_zero((const uint8_t *)s_clr, sizeof(s_clr));
    if (s_clr_unread) return false;
    if (!s_clr_any) return !smp_storage_exists(CLR_KEY) || smp_storage_delete(CLR_KEY) == ESP_OK;
    return smp_storage_save_blob_sync(CLR_KEY, s_clr, sizeof(s_clr)) == ESP_OK;
}
/* the step is done, or it is done again */
static bool clr_done(int step, int slot)
{
    clr_set(step, slot, false);
    if (clr_save()) return true;
    clr_set(step, slot, true);
    s_clr_any = true;
    return false;
}

#if CONFIG_SIMPLEGO_FILES
static bool look_nothing(history_message_t *m, void *ctx)
{
    (void)m; (void)ctx;
    return false;
}
/* a file's message came after the clearing (or the card does not say) */
static bool line_there(int slot, const char *msg_id)
{
    return smp_history_update_by_id((uint8_t)slot, msg_id, look_nothing, NULL) != ESP_ERR_NOT_FOUND;
}
#endif

/* the messages, their sealed file and key, what waits to be sent and the
 * timers of disappearing ones; the contact, its ratchet, its Space links
 * and the files in the Vault stay; a file that is only in this chat goes
 * (Phone 37). True: nothing is left to do. */
static bool clear_steps(int slot)
{
    if (clr_is(CLR_WAITING, slot)) {
        smp_history_hold((uint8_t)slot, true);
        timed_slot_gone(slot);
        outbox_delete(slot);
#if CONFIG_SIMPLEGO_FILES
        sg_filewait_done(slot, NULL);
#endif
        if (!clr_done(CLR_WAITING, slot)) return false;
    }
    if (clr_is(CLR_CHAT, slot)) {
        smp_history_hold((uint8_t)slot, true);
        if (smp_history_delete((uint8_t)slot) != ESP_OK || !clr_done(CLR_CHAT, slot)) return false;
        smp_history_hold((uint8_t)slot, false);
        ESP_LOGI(TAG, "contact [%d]: history cleared", slot);
    }
#if CONFIG_SIMPLEGO_FILES
    if (clr_is(CLR_FILES, slot) && (sg_files_chat_cleared(slot, line_there) != SG_FILES_OK)) return false;
#endif
    return !clr_is(CLR_FILES, slot) || clr_done(CLR_FILES, slot);
}

static bool chat_clear(int slot)
{
    for (int i = 0; i < CLR_STEPS; i++) clr_set(i, slot, true);
    if (!clr_save()) {
        for (int i = 0; i < CLR_STEPS; i++) clr_set(i, slot, false);
        clr_save();
        ESP_LOGE(TAG, "contact [%d]: history not cleared, the key store did not take it", slot);
        return false;
    }
    if (!clear_steps(slot)) ESP_LOGW(TAG, "contact [%d]: not all of the history is cleared yet", slot);
    return true;
}

/* true: a chat's messages went */
static bool clear_again(void)
{
    bool changed = false;
    if (!s_clr_any || esp_timer_get_time() / 1000 < s_clr_next_ms) return false;
    for (int i = 0; i < 128; i++) {
        bool chat = clr_is(CLR_CHAT, i) || clr_is(CLR_WAITING, i);
        if (!chat && !clr_is(CLR_FILES, i)) continue;
        clear_steps(i);
        changed |= chat && !clr_is(CLR_CHAT, i);
    }
    s_clr_next_ms = esp_timer_get_time() / 1000 + CLR_AGAIN_MS;
    return changed;
}

void chat_local_finish(void)
{
    size_t n = 0;
    memset(s_clr, 0, sizeof(s_clr));
    s_clr_any = false;
    for (int i = 0; i < 128; i++) smp_history_hold((uint8_t)i, false);
    esp_err_t err = smp_storage_load_blob(CLR_KEY, s_clr, sizeof(s_clr), &n);
    s_clr_unread = err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND && !smp_storage_gone(CLR_KEY);
    if (err != ESP_OK || n != sizeof(s_clr)) {
        memset(s_clr, 0, sizeof(s_clr));
        return;
    }
    s_clr_any = true;
    s_clr_next_ms = 0;
    clear_again();
}

void chat_local_forget(int slot)
{
    if (slot < 0 || slot >= 128) return;
    bool any = false;
    for (int i = 0; i < CLR_STEPS; i++) {
        any |= clr_is(i, slot);
        clr_set(i, slot, false);
    }
    if (any) clr_save();
    smp_history_hold((uint8_t)slot, false);
}

bool chat_local_process(void)
{
    bool changed = clear_again();
    for (;;) {
        op_t op = 0;
        int slot = -1;
        portENTER_CRITICAL(&s_lock);
        if (s_n > 0) {
            op = (op_t)s_q[0].op;
            slot = s_q[0].slot;
            s_n--;
            memmove(&s_q[0], &s_q[1], (size_t)s_n * sizeof(s_q[0]));
            memset(&s_q[s_n], 0, sizeof(s_q[0]));
        }
        portEXIT_CRITICAL(&s_lock);
        if (slot < 0) return changed;
        if (op == OP_VERIFY_COUNT) {
            verified_count();
            continue;
        }
        if (!sg_contact_is_active(slot)) continue;
        switch (op) {
        case OP_UNREAD:
            if (smp_history_mark_unread((uint8_t)slot) == ESP_OK) {
                ESP_LOGI(TAG, "contact [%d]: marked unread", slot);
                changed = true;
            }
            break;
        case OP_CLEAR:
            if (chat_clear(slot)) changed = true;
            break;
        case OP_CODE:
            code_compute(slot);
            break;
        case OP_VERIFY_ON:
            verify_set(slot, true);
            break;
        case OP_VERIFY_OFF:
            verify_set(slot, false);
            break;
        default:
            break;
        }
    }
}

void chat_local_drop(void)
{
    portENTER_CRITICAL(&s_lock);
    s_n = 0;
    memset(s_q, 0, sizeof(s_q));
    s_verified = -1;                /* the next profile's count is its own */
    portEXIT_CRITICAL(&s_lock);
    sg_security_code_drop();
}
