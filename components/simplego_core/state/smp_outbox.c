/**
 * SimpleGo - smp_outbox.c
 * The device's own messages on their way (see smp_outbox.h)
 *
 * Index "obx_XX": magic, count, next record number, the record numbers in
 * order (oldest first). Message "obm_XXYY" (YY the record number, 0..63):
 * magic 'm', session, ui_seq, timestamp, chat message id, text length,
 * text; Phone 23b, a reply or a forwarded message: magic 'n' with the
 * extra's flags and the quoted id after the chat message id.
 * A message is written before the index names it; the index drops it
 * before the record is deleted, so a reset between the two leaves at most
 * an unnamed record, which the next message with that number overwrites.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "smp_outbox.h"
#include "smp_storage.h"
#include "simplego_core.h"     /* SG_MAX_CONTACTS */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_log.h"
#include "esp_random.h"
#include "esp_heap_caps.h"
#include "nvs.h"            /* ESP_ERR_NVS_NOT_FOUND */
#include "sodium.h"

static const char *TAG = "OUTBOX";

#define IDX_MAGIC  0x4F         /* 'O' */
#define MSG_MAGIC  0x6D         /* 'm' */
#define MSG_MAGIC_X 0x6E        /* 'n': Phone 23b, with the extra */
#define X_FORWARDED 0x01
#define REC_IDS    64           /* record numbers cycle through 0..63 */

typedef struct __attribute__((packed)) {
    uint8_t magic;
    uint8_t n;
    uint8_t next;
    uint8_t ids[OUTBOX_MAX];
} obx_index_t;

typedef struct __attribute__((packed)) {
    uint8_t  magic;
    uint32_t session;
    uint32_t ui_seq;
    int64_t  timestamp;
    char     msg_id[OUTBOX_ID_MAX];
    uint16_t len;
    char     text[OUTBOX_TEXT_MAX];
} obx_rec_t;

#define REC_HEAD  (sizeof(obx_rec_t) - OUTBOX_TEXT_MAX)

typedef struct __attribute__((packed)) {
    uint8_t  magic;
    uint32_t session;
    uint32_t ui_seq;
    int64_t  timestamp;
    char     msg_id[OUTBOX_ID_MAX];
    uint8_t  xflags;
    char     quote_id[OUTBOX_QUOTE_MAX];
    uint16_t len;
    char     text[OUTBOX_TEXT_MAX];
} obx_rec_x_t;

#define REC_X_HEAD (sizeof(obx_rec_x_t) - OUTBOX_TEXT_MAX)

/* a record of either kind */
typedef union {
    uint8_t magic;
    obx_rec_t m;
    obx_rec_x_t x;
} obx_any_t;

static bool extra_any(const outbox_extra_t *x)
{
    return x && (x->quote_id[0] || x->forwarded);
}

static uint8_t s_count[SG_MAX_CONTACTS];
/* Phone 38: contacts of whose messages a line is missing in the chat (the
 * card did not take it): nothing goes out for them until it is there */
static bool s_held[SG_MAX_CONTACTS];
static uint32_t s_session;

/* Phone 27: a record holds up to SG_TEXT_MAX bytes: PSRAM, not the
 * internal heap */
static obx_any_t *rec_alloc(void)
{
    return heap_caps_calloc(1, sizeof(obx_any_t), MALLOC_CAP_SPIRAM);
}

static void rec_free(obx_any_t *r)
{
    sodium_memzero(r, sizeof(*r));
    heap_caps_free(r);
}

static outbox_msg_t *msg_alloc(void)
{
    return heap_caps_calloc(1, sizeof(outbox_msg_t), MALLOC_CAP_SPIRAM);
}

static void msg_free(outbox_msg_t *m)
{
    sodium_memzero(m, sizeof(*m));
    heap_caps_free(m);
}

static uint32_t s_bytes;            /* waiting text, all slots (Phone 27) */

/* the text length a stored record holds, -1 if it does not read */
static int rec_text_len(int slot, int id);

static bool slot_ok(int slot) { return slot >= 0 && slot < SG_MAX_CONTACTS; }

static void idx_key(int slot, char *k, size_t n) { snprintf(k, n, "obx_%02x", (unsigned)slot); }
static void rec_key(int slot, int id, char *k, size_t n)
{
    snprintf(k, n, "obm_%02x%02x", (unsigned)slot, (unsigned)id);
}

/* Phone 38: its index is there and does not read: what waits in it is not
 * gone. Read again with the next connection. */
static bool s_unread[SG_MAX_CONTACTS];

static bool idx_load(int slot, obx_index_t *ix)
{
    memset(ix, 0, sizeof(*ix));
    char k[12];
    idx_key(slot, k, sizeof(k));
    size_t got = 0;
    if (!smp_storage_exists(k)) return true;             /* none: empty */
    if (smp_storage_load_blob(k, ix, sizeof(*ix), &got) != ESP_OK || got != sizeof(*ix) ||
        ix->magic != IDX_MAGIC || ix->n > OUTBOX_MAX || ix->next >= REC_IDS) {
        ESP_LOGE(TAG, "contact [%d]: outbox index unreadable", slot);
        memset(ix, 0, sizeof(*ix));
        return false;
    }
    return true;
}

static bool idx_save(int slot, const obx_index_t *ix)
{
    char k[12];
    idx_key(slot, k, sizeof(k));
    if (ix->n == 0) {
        smp_storage_delete(k);
        return !smp_storage_exists(k);
    }
    return smp_storage_save_blob_sync(k, ix, sizeof(*ix)) == ESP_OK;
}

void outbox_load(void)
{
    if (s_session == 0) s_session = esp_random() | 1u;
    s_bytes = 0;
    int total = 0, slots = 0;
    for (int i = 0; i < SG_MAX_CONTACTS; i++) {
        obx_index_t ix;
        s_unread[i] = !idx_load(i, &ix);
        s_count[i] = ix.n;
        if (ix.n) {
            total += ix.n;
            slots++;
            for (int k = 0; k < ix.n; k++) {
                int len = rec_text_len(i, ix.ids[k]);
                if (len > 0) s_bytes += (uint32_t)len;
            }
        }
    }
    if (total) ESP_LOGI(TAG, "%d message(s) of %d contact(s) wait to be sent", total, slots);
}

static void flush_reset(void);

void outbox_reset(void)
{
    memset(s_count, 0, sizeof(s_count));
    memset(s_held, 0, sizeof(s_held));
    memset(s_unread, 0, sizeof(s_unread));
    s_bytes = 0;
    s_session = 0;
    flush_reset();
}

int outbox_count(int slot)
{
    return slot_ok(slot) ? s_count[slot] : 0;
}

uint32_t outbox_bytes(void)
{
    return s_bytes;
}

static int rec_text_len(int slot, int id)
{
    obx_any_t *a = rec_alloc();
    if (!a) return -1;
    char k[12];
    rec_key(slot, id, k, sizeof(k));
    size_t got = 0;
    int len = -1;
    if (smp_storage_load_blob(k, a, sizeof(*a), &got) == ESP_OK && got >= 1) {
        if (a->magic == MSG_MAGIC_X && got >= REC_X_HEAD) len = (int)(got - REC_X_HEAD);
        else if (a->magic == MSG_MAGIC && got >= REC_HEAD) len = (int)(got - REC_HEAD);
    }
    rec_free(a);
    return len;
}

/* the next slot at or after from (wrapping) with a message to send, -1:
 * none has one */
static int next_slot(int from)
{
    if (!slot_ok(from)) from = 0;
    for (int k = 0; k < SG_MAX_CONTACTS; k++) {
        int i = (from + k) % SG_MAX_CONTACTS;
        if (s_count[i] && !s_held[i]) return i;
    }
    return -1;
}

/* Store m as the newest message of slot (the session is set here).
 * OUTBOX_OK once it is written. now: it goes out at once, the limit of the
 * waiting text may be passed by it */
static outbox_result_t add(int slot, const outbox_msg_t *m, bool now)
{
    if (!slot_ok(slot) || !m) return OUTBOX_ERR;
    if (s_session == 0) s_session = esp_random() | 1u;
    obx_index_t ix;
    if (!idx_load(slot, &ix)) return OUTBOX_ERR;
    if (ix.n >= OUTBOX_MAX) return OUTBOX_FULL;
    /* Phone 27: a whole text or nothing */
    size_t len = strnlen(m->text, OUTBOX_TEXT_MAX);
    if (len >= OUTBOX_TEXT_MAX) return OUTBOX_ERR;
    if (s_bytes + len > OUTBOX_BYTES_MAX + (now ? SG_TEXT_MAX : 0)) return OUTBOX_FULL;

    obx_any_t *a = rec_alloc();
    if (!a) return OUTBOX_ERR;
    obx_rec_x_t *rx = &a->x;
    size_t rec_len;
    if (extra_any(&m->extra)) {
        rx->magic = MSG_MAGIC_X;
        rx->session = s_session;
        rx->ui_seq = m->ui_seq;
        rx->timestamp = m->timestamp;
        memcpy(rx->msg_id, m->msg_id, sizeof(rx->msg_id));
        rx->msg_id[OUTBOX_ID_MAX - 1] = '\0';
        rx->xflags = m->extra.forwarded ? X_FORWARDED : 0;
        memcpy(rx->quote_id, m->extra.quote_id, sizeof(rx->quote_id));
        rx->quote_id[OUTBOX_QUOTE_MAX - 1] = '\0';
        rx->len = (uint16_t)len;
        memcpy(rx->text, m->text, len);
        rec_len = REC_X_HEAD + len;
    } else {
        obx_rec_t *r = &a->m;
        r->magic = MSG_MAGIC;
        r->session = s_session;
        r->ui_seq = m->ui_seq;
        r->timestamp = m->timestamp;
        memcpy(r->msg_id, m->msg_id, sizeof(r->msg_id));
        r->msg_id[OUTBOX_ID_MAX - 1] = '\0';
        r->len = (uint16_t)len;
        memcpy(r->text, m->text, len);
        rec_len = REC_HEAD + len;
    }

    uint8_t id = ix.next;
    char k[12];
    rec_key(slot, id, k, sizeof(k));
    bool ok = smp_storage_save_blob_sync(k, a, rec_len) == ESP_OK;
    rec_free(a);
    if (!ok) {
        ESP_LOGE(TAG, "contact [%d]: pending message not stored", slot);
        return OUTBOX_ERR;
    }
    ix.magic = IDX_MAGIC;
    ix.ids[ix.n++] = id;
    ix.next = (uint8_t)((id + 1) % REC_IDS);
    if (!idx_save(slot, &ix)) {
        smp_storage_delete(k);
        ESP_LOGE(TAG, "contact [%d]: outbox index not stored", slot);
        return OUTBOX_ERR;
    }
    s_count[slot] = ix.n;
    s_bytes += (uint32_t)len;
    return OUTBOX_OK;
}

static bool drop(int slot, int at);

/* The message at place at (0: the oldest) of slot into *out: 1. 0: it does
 * not read and is dropped, it would block the rest (its line in the chat
 * says failed when the chat is opened: smp_own_msg.c). -1: not now. *out's
 * ui_seq is 0 if it was queued in an earlier run. */
static int peek(int slot, int at, outbox_msg_t *out)
{
    if (!slot_ok(slot) || !out || at >= s_count[slot]) return -1;
    obx_index_t ix;
    if (!idx_load(slot, &ix) || at >= ix.n) {
        s_count[slot] = ix.n;
        return -1;
    }
    obx_any_t *a = rec_alloc();
    if (!a) return -1;
    obx_rec_t *r = &a->m;
    obx_rec_x_t *rx = &a->x;
    char k[12];
    rec_key(slot, ix.ids[at], k, sizeof(k));
    size_t got = 0;
    esp_err_t err = smp_storage_load_blob(k, a, sizeof(*a), &got);
    if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND && err != ESP_ERR_INVALID_SIZE && !smp_storage_gone(k)) {
        ESP_LOGE(TAG, "contact [%d]: a pending message cannot be read now, it stays", slot);
        rec_free(a);
        return -1;
    }
    bool ok = err == ESP_OK && got >= 1;
    bool ext = ok && a->magic == MSG_MAGIC_X;
    if (ext) {
        ok = got >= REC_X_HEAD && rx->len < OUTBOX_TEXT_MAX && got == REC_X_HEAD + rx->len;
    } else {
        ok = ok && got >= REC_HEAD && r->magic == MSG_MAGIC && r->len < OUTBOX_TEXT_MAX && got == REC_HEAD + r->len;
    }
    if (ok) {
        memset(out, 0, sizeof(*out));
        out->session = ext ? rx->session : r->session;
        uint32_t seq = ext ? rx->ui_seq : r->ui_seq;
        out->ui_seq = out->session == s_session ? seq : 0;
        out->timestamp = ext ? rx->timestamp : r->timestamp;
        memcpy(out->msg_id, ext ? rx->msg_id : r->msg_id, sizeof(out->msg_id));
        out->msg_id[OUTBOX_ID_MAX - 1] = '\0';
        uint16_t len = ext ? rx->len : r->len;
        memcpy(out->text, ext ? rx->text : r->text, len);
        out->text[len] = '\0';
        if (ext) {
            memcpy(out->extra.quote_id, rx->quote_id, sizeof(out->extra.quote_id));
            out->extra.quote_id[OUTBOX_QUOTE_MAX - 1] = '\0';
            out->extra.forwarded = (rx->xflags & X_FORWARDED) != 0;
        }
    } else {
        ESP_LOGE(TAG, "contact [%d]: pending message unreadable, dropped", slot);
    }
    rec_free(a);
    if (ok) return 1;
    return drop(slot, at) ? 0 : -1;
}

/* The message at place at of slot leaves the outbox. False: the key store
 * did not take that. */
static bool drop(int slot, int at)
{
    obx_index_t ix;
    if (!idx_load(slot, &ix) || at >= ix.n) {
        s_count[slot] = ix.n;
        return true;
    }
    uint8_t id = ix.ids[at];
    int len = rec_text_len(slot, id);
    memmove(ix.ids + at, ix.ids + at + 1, (size_t)(ix.n - 1 - at));
    ix.n--;
    ix.ids[ix.n] = 0;
    if (!idx_save(slot, &ix)) {
        ESP_LOGE(TAG, "contact [%d]: outbox index not stored", slot);
        return false;
    }
    char k[12];
    rec_key(slot, id, k, sizeof(k));
    smp_storage_delete(k);
    s_count[slot] = ix.n;
    if (len > 0) s_bytes = s_bytes > (uint32_t)len ? s_bytes - (uint32_t)len : 0;
    return true;
}

/* the place of the message msg_id in slot's order, -1: it does not wait */
#define FIND_UNKNOWN (-2)       /* one of them does not read now */
static int find(int slot, const char *msg_id)
{
    if (!slot_ok(slot) || !msg_id || !msg_id[0] || s_count[slot] == 0) return -1;
    outbox_msg_t *m = msg_alloc();
    int at = -1;
    for (int i = 0; m && at < 0 && i < s_count[slot]; ) {
        int r = peek(slot, i, m);
        if (r < 0) {
            at = FIND_UNKNOWN;
            break;
        }
        if (r > 0 && strcmp(m->msg_id, msg_id) == 0) at = i;
        i += r;
    }
    if (m) msg_free(m);
    return at;
}

bool outbox_has(int slot, const char *msg_id)
{
    if (slot_ok(slot) && s_unread[slot]) return true;       /* not known: it is not said to be gone */
    int at = find(slot, msg_id);
    return at >= 0 || at == FIND_UNKNOWN;
}

void outbox_remove(int slot, const char *msg_id)
{
    int at = find(slot, msg_id);
    if (at >= 0 && drop(slot, at)) ESP_LOGI(TAG, "contact [%d]: a waiting message was removed, it is not sent", slot);
}

static void went_forget(int slot);

void outbox_delete(int slot)
{
    if (!slot_ok(slot)) return;
    s_held[slot] = false;
    went_forget(slot);
    obx_index_t ix;
    idx_load(slot, &ix);
    for (int i = 0; i < ix.n; i++) {
        int len = rec_text_len(slot, ix.ids[i]);
        if (len > 0) s_bytes = s_bytes > (uint32_t)len ? s_bytes - (uint32_t)len : 0;
    }
    char k[12];
    for (int id = 0; id < REC_IDS; id++) {           /* named or not */
        rec_key(slot, id, k, sizeof(k));
        if (smp_storage_exists(k)) smp_storage_delete(k);
    }
    idx_key(slot, k, sizeof(k));
    smp_storage_delete(k);
    s_count[slot] = 0;
}

/* ---------------- what the core does with a typed message ---------------- */

static const outbox_ops_t *s_ops;
static int64_t  s_next_ms;          /* no flush before this (monotonic) */
static uint32_t s_backoff_ms;
static int      s_from;             /* the slot the next flush starts at */
static int64_t  s_card_ms;          /* no try for s_held before this */
static uint32_t s_card_backoff_ms;

/* Phone 38: went out (or failed), but its line does not say so yet: it is
 * not sent again in this run */
#define WENT_MAX 4
static struct {
    bool used, sent, waited;
    int16_t slot;
    char id[OUTBOX_ID_MAX];
} s_went[WENT_MAX];

static int went_at(int slot)        /* slot -1: a free place */
{
    for (int i = 0; i < WENT_MAX; i++) {
        if (slot < 0 ? !s_went[i].used : s_went[i].used && s_went[i].slot == slot) return i;
    }
    return -1;
}

static void went_forget(int slot)
{
    int i = went_at(slot);
    if (i >= 0) memset(&s_went[i], 0, sizeof(s_went[i]));
}

void outbox_set_ops(const outbox_ops_t *ops) { s_ops = ops; }

void outbox_connected(void)
{
    for (int i = 0; i < SG_MAX_CONTACTS; i++) {
        obx_index_t ix;
        if (!s_unread[i] || !idx_load(i, &ix)) continue;
        s_unread[i] = false;
        s_count[i] = ix.n;
        for (int k = 0; k < ix.n; k++) {
            int len = rec_text_len(i, ix.ids[k]);
            if (len > 0) s_bytes += (uint32_t)len;
        }
    }
    s_next_ms = 0;
    s_backoff_ms = 0;
    s_card_ms = 0;
    s_card_backoff_ms = 0;
}

static void wait_after_no_connection(int slot)
{
    s_backoff_ms = s_backoff_ms ? s_backoff_ms * 2 : OUTBOX_RETRY_FIRST_MS;
    if (s_backoff_ms > OUTBOX_RETRY_MAX_MS) s_backoff_ms = OUTBOX_RETRY_MAX_MS;
    s_next_ms = s_ops->now_ms() + s_backoff_ms;
    s_from = (slot + 1) % SG_MAX_CONTACTS;          /* the others first next time */
}

/* a line the card did not take, or the end of a message the key store did
 * not take: settle() tries again after a pause */
static void card_pause(void)
{
    s_card_backoff_ms = s_card_backoff_ms ? s_card_backoff_ms * 2 : OUTBOX_RETRY_FIRST_MS;
    if (s_card_backoff_ms > OUTBOX_RETRY_MAX_MS) s_card_backoff_ms = OUTBOX_RETRY_MAX_MS;
    s_card_ms = s_ops->now_ms() + s_card_backoff_ms;
}

static void hold(int slot)
{
    s_held[slot] = true;
    card_pause();
}

/* what went out leaves the outbox once its line says so */
static bool went_finish(int slot)
{
    int i = went_at(slot);
    if (i < 0) return true;
    if (!s_ops->done(slot, s_went[i].id, s_went[i].sent, s_went[i].waited)) return false;
    int at = find(slot, s_went[i].id);
    if (at >= 0 && !drop(slot, at)) return false;
    memset(&s_went[i], 0, sizeof(s_went[i]));
    return true;
}

/* The chat and the outbox of slot say the same: every message here has its
 * line, in order, and one whose line says that it is done goes. False: the
 * card or the key store did not take it, or did not say. */
static bool settle(int slot, bool *added)
{
    if (!went_finish(slot)) return false;
    outbox_msg_t *m = msg_alloc();
    if (!m) return false;
    bool ok = true;
    for (int i = 0; ok && i < s_count[slot]; ) {
        int r = peek(slot, i, m);
        if (r < 0) ok = false;
        if (r <= 0) continue;
        switch (s_ops->line(slot, m->msg_id, m->timestamp)) {
        case OUTBOX_LINE_WAITS:
            i++;
            break;
        case OUTBOX_LINE_NONE:
            ok = s_ops->note(slot, m);
            if (ok && added) *added = true;
            i++;
            break;
        case OUTBOX_LINE_DONE:
        case OUTBOX_LINE_REMOVED:
            ok = drop(slot, i);
            break;
        default:
            ok = false;
            break;
        }
    }
    msg_free(m);
    s_held[slot] = !ok;
    return ok;
}

bool outbox_lines(void)
{
    bool added = false;
    if (!s_ops) return false;
    for (int i = 0; i < SG_MAX_CONTACTS; i++) {
        if (!s_count[i]) continue;
        int here = s_ops->contact_active(i);
        if (here == 0) outbox_delete(i);                    /* no line for a contact that is gone */
        else if (here > 0 && !settle(i, &added)) hold(i);
    }
    if (added) ESP_LOGI(TAG, "a waiting message was missing in its chat, added");
    return added;
}

static const outbox_extra_t s_none;

/* m, whose line is in the chat, goes out. waited: not at once */
static void send_one(int slot, const outbox_msg_t *m, bool waited)
{
    outbox_send_t r = s_ops->send(slot, m->text, m->msg_id, &m->extra);
    /* a message that was to go out at once may be too much to wait */
    bool full = r == OUTBOX_SEND_NO_CONNECTION && !waited && s_bytes > OUTBOX_BYTES_MAX;
    if (r == OUTBOX_SEND_NO_CONNECTION && !full) {
        if (!waited) s_ops->told(slot, m->ui_seq, OUTBOX_TOLD_WAITS);
        wait_after_no_connection(slot);
        ESP_LOGW(TAG, "contact [%d]: relay not reachable, next try in %lu s", slot,
                 (unsigned long)(s_backoff_ms / 1000));
        return;
    }
    s_ops->told(slot, m->ui_seq,
                r == OUTBOX_SEND_OK ? OUTBOX_TOLD_SENT : full ? OUTBOX_TOLD_FULL : OUTBOX_TOLD_FAILED);
    int i = went_at(-1);
    if (i >= 0) {                                   /* asked for before the send */
        s_went[i].used = true;
        s_went[i].sent = r == OUTBOX_SEND_OK;
        s_went[i].waited = waited;
        s_went[i].slot = (int16_t)slot;
        memcpy(s_went[i].id, m->msg_id, sizeof(s_went[i].id));
    }
    if (!went_finish(slot)) hold(slot);
    s_backoff_ms = 0;
    s_next_ms = 0;
    s_from = slot;
}

void outbox_store(int slot, uint32_t seq, const char *text)
{
    outbox_store_ex(slot, seq, text, NULL);
}

void outbox_store_ex(int slot, uint32_t seq, const char *text, const outbox_extra_t *x)
{
    outbox_submit_ex(slot, seq, text, x, true);
}

void outbox_submit(int slot, uint32_t seq, const char *text, bool offline)
{
    outbox_submit_ex(slot, seq, text, NULL, offline);
}

void outbox_submit_ex(int slot, uint32_t seq, const char *text, const outbox_extra_t *x, bool offline)
{
    if (!s_ops || !text || !slot_ok(slot)) return;
    if (!x) x = &s_none;
    /* behind the messages that wait, in order */
    bool now = !offline && s_count[slot] == 0 && went_at(-1) >= 0;
    outbox_msg_t *m = msg_alloc();
    outbox_result_t r = OUTBOX_ERR;
    size_t len = strlen(text);
    /* Phone 27: never cut; the core refuses longer texts before this */
    if (m && len < sizeof(m->text) && s_ops->new_msg_id(m->msg_id)) {
        m->ui_seq = seq;
        m->timestamp = s_ops->unix_time();
        m->extra = *x;
        memcpy(m->text, text, len + 1);
        r = add(slot, m, now);
    }
    if (r != OUTBOX_OK) {
        ESP_LOGE(TAG, "contact [%d]: message refused, %s", slot,
                 r == OUTBOX_FULL ? "too many messages wait" : "not stored");
        s_ops->told(slot, seq, r == OUTBOX_FULL ? OUTBOX_TOLD_FULL : OUTBOX_TOLD_FAILED);
        s_ops->refused(slot, text, x);
    } else {
        /* the lines keep the order of the messages */
        bool noted = s_held[slot] ? settle(slot, NULL) : s_ops->note(slot, m);
        if (!noted) {
            ESP_LOGE(TAG, "contact [%d]: the chat does not take the message, it waits", slot);
            hold(slot);
        }
        if (noted && now) {
            send_one(slot, m, false);
        } else {
            ESP_LOGI(TAG, "contact [%d]: message waits for its relay (%d pending)", slot, s_count[slot]);
            s_ops->told(slot, seq, OUTBOX_TOLD_WAITS);
        }
    }
    if (m) msg_free(m);
}

/* the lines the card did not take, after their pause */
static void held_again(void)
{
    if (s_ops->now_ms() < s_card_ms) return;
    bool failed = false;
    for (int i = 0; i < SG_MAX_CONTACTS; i++) {
        if (!s_held[i]) continue;
        int here = s_ops->contact_active(i);
        if (here == 0) outbox_delete(i);
        else if (here > 0 && !settle(i, NULL)) failed = true;
    }
    if (failed) card_pause();
    else s_card_backoff_ms = 0;
}

void outbox_flush(bool offline)
{
    if (!s_ops) return;
    held_again();
    if (offline || s_ops->now_ms() < s_next_ms || went_at(-1) < 0) return;
    int slot = next_slot(s_from);
    if (slot < 0) return;
    int here = s_ops->contact_active(slot);
    if (here <= 0) {
        if (here == 0) outbox_delete(slot);           /* the contact is gone */
        else s_from = (slot + 1) % SG_MAX_CONTACTS;   /* it cannot be read now: its messages stay */
        return;
    }
    outbox_msg_t *m = msg_alloc();
    if (!m) return;
    int r = peek(slot, 0, m);
    if (r < 0 && s_count[slot]) hold(slot);
    if (r > 0) {
        /* what its line says counts: it may have gone out before a power
         * cut, or the user removed it */
        if (s_ops->line(slot, m->msg_id, m->timestamp) == OUTBOX_LINE_WAITS) {
            ESP_LOGI(TAG, "contact [%d]: %d waiting, sending the oldest", slot, outbox_count(slot));
            send_one(slot, m, true);
        } else if (!settle(slot, NULL)) {
            hold(slot);
        }
    }
    msg_free(m);
}

static void flush_reset(void)
{
    s_next_ms = 0;
    s_backoff_ms = 0;
    s_from = 0;
    s_card_ms = 0;
    s_card_backoff_ms = 0;
    memset(s_went, 0, sizeof(s_went));
}
