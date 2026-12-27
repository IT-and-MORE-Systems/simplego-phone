/**
 * SimpleGo - smp_own_msg.c
 * Phone 38: the lines of the device's own texts in their chat
 * (smp_own_msg.h). Moved out of smp_tasks.c, so that the power cut test
 * runs it as the device does.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "smp_own_msg.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "sodium.h"

#include "smp_chat_rx.h"        /* chat_rx_new_msg_id */
#include "smp_contacts.h"
#include "smp_handshake.h"      /* handshake_get_last_msg_id */
#include "smp_history.h"
#include "smp_msg_act.h"
#include "smp_outbox.h"
#include "smp_storage.h"
#include "smp_tasks.h"

static const char *TAG = "SMP_APP";

/* Append an own text. False: not on the card */
static bool line_add(int slot, const char *text, const char *msg_id, uint8_t status, int64_t ts,
                     const outbox_extra_t *x)
{
    /* Phone 23b: in PSRAM, not on the App Task's stack */
    history_message_t *h = heap_caps_calloc(1, sizeof(*h), MALLOC_CAP_SPIRAM);
    if (!h) {
        ESP_LOGE(TAG, "No memory for an own message of contact [%d]", slot);
        return false;
    }
    h->direction = HISTORY_DIR_SENT;
    h->delivery_status = status;
    h->timestamp = ts;
    /* The chat message id: the peer's reactions refer to it */
    if (msg_id) snprintf(h->msg_id, sizeof(h->msg_id), "%s", msg_id);
    size_t len = strlen(text);
    if (len > HISTORY_MAX_TEXT - 1) len = HISTORY_MAX_TEXT - 1;
    h->text_len = (uint16_t)len;
    memcpy(h->text, text, len);
    h->text[len] = '\0';
    msg_act_history_fields(slot, x, h);         /* a reply's quote, the forwarded mark */
    bool ok = smp_history_append((uint8_t)slot, h) == ESP_OK;
    sodium_memzero(h, sizeof(*h));
    heap_caps_free(h);
    return ok;
}

static bool set_status(history_message_t *m, void *ctx)
{
    uint8_t st = *(const uint8_t *)ctx;
    if (m->delivery_status == st || (m->flags & HISTORY_FLAG_REMOVED)) return false;
    m->delivery_status = st;
    return true;
}

static bool look(history_message_t *m, void *ctx)
{
    outbox_line_t *l = ctx;
    if (m->flags & HISTORY_FLAG_REMOVED) *l = OUTBOX_LINE_REMOVED;
    else *l = m->delivery_status == HISTORY_STATUS_PENDING ? OUTBOX_LINE_WAITS : OUTBOX_LINE_DONE;
    return false;                               /* only read */
}

static outbox_send_t own_send(int slot, const char *text, const char *msg_id, const outbox_extra_t *x)
{
    switch (msg_act_send_text(slot, text, msg_id, x)) {
    case PEER_SEND_OK:            return OUTBOX_SEND_OK;
    case PEER_SEND_NO_CONNECTION: return OUTBOX_SEND_NO_CONNECTION;
    default:                      return OUTBOX_SEND_FAILED;
    }
}

static outbox_line_t own_line(int slot, const char *msg_id, int64_t written)
{
    outbox_line_t l = OUTBOX_LINE_NONE;
    esp_err_t err = smp_history_look_own((uint8_t)slot, msg_id, written, look, &l);
    if (err == ESP_ERR_NOT_FOUND) return OUTBOX_LINE_NONE;
    return err == ESP_OK ? l : OUTBOX_LINE_ERR;
}

static bool own_note(int slot, const outbox_msg_t *m)
{
    return line_add(slot, m->text, m->msg_id, HISTORY_STATUS_PENDING, m->timestamp, &m->extra);
}

/* Phone 38: what became of the last messages that waited. Their line may be
 * on another card than the one in the device now; when that one is back, it
 * must not say "not sent" about a message the contact has. */
#define WENT_KEY  "own_went"
#define WENT_MAX  64
typedef struct {
    uint8_t version, next;
    struct {
        char id[OUTBOX_ID_MAX];
        uint8_t st;
    } e[WENT_MAX];
} went_t;

static went_t *went_load(void)
{
    went_t *w = heap_caps_calloc(1, sizeof(*w), MALLOC_CAP_SPIRAM);
    size_t n = 0;
    if (w && (smp_storage_load_blob(WENT_KEY, w, sizeof(*w), &n) != ESP_OK || n != sizeof(*w) || w->version != 1)) {
        memset(w, 0, sizeof(*w));
        w->version = 1;
    }
    return w;
}

static int went_find(const went_t *w, const char *id)
{
    for (int i = 0; w && id[0] && i < WENT_MAX; i++)
        if (strncmp(w->e[i].id, id, OUTBOX_ID_MAX) == 0) return i;
    return -1;
}

static void went_note(const char *id, uint8_t st)
{
    went_t *w = went_load();
    if (!w) return;
    int i = went_find(w, id);
    if (i < 0) {
        i = w->next % WENT_MAX;
        w->next = (uint8_t)((i + 1) % WENT_MAX);
    }
    snprintf(w->e[i].id, OUTBOX_ID_MAX, "%s", id);
    w->e[i].st = st;
    if (smp_storage_save_blob_sync(WENT_KEY, w, sizeof(*w)) != ESP_OK) ESP_LOGW(TAG, "what became of a message was not noted");
    heap_caps_free(w);
}

static bool own_done(int slot, const char *msg_id, bool sent, bool waited)
{
    uint8_t st = sent ? HISTORY_STATUS_SENT : HISTORY_STATUS_FAILED;
    esp_err_t err = smp_history_update_by_id((uint8_t)slot, msg_id, set_status, &st);
    if (err == ESP_ERR_NOT_FOUND || (err == ESP_OK && waited)) went_note(msg_id, st);
    if (err == ESP_ERR_NOT_FOUND) {
        ESP_LOGW(TAG, "contact [%d]: a sent message has no line in the chat any more", slot);
        return true;
    }
    if (err != ESP_OK) return false;
    /* the open chat shows it; one sent at once has its mark from told() */
    if (waited && smp_get_active_contact() == slot && !smp_history_show_new(slot)) {
        smp_request_load_history(slot);
    }
    return true;
}

static void own_refused(int slot, const char *text, const outbox_extra_t *x)
{
    /* survives a restart with the failed mark */
    line_add(slot, text, NULL, HISTORY_STATUS_FAILED, (int64_t)time(NULL), x);
}

static void own_told(int slot, uint32_t seq, outbox_told_t what)
{
    switch (what) {
    case OUTBOX_TOLD_WAITS:
        ESP_LOGI(TAG, "   [WAIT] contact [%d]: message waits for its relay seq=%lu", slot, (unsigned long)seq);
        if (seq) smp_notify_ui_delivery_status(seq, MSG_STATUS_SENDING, slot);
        break;
    case OUTBOX_TOLD_SENT:
        ESP_LOGI(TAG, "   [OK] Message sent! seq=%lu", (unsigned long)seq);
        if (seq) {
            smp_notify_ui_delivery_status(seq, MSG_STATUS_SENT, slot);
            smp_register_msg_mapping(slot, seq, handshake_get_last_msg_id());
        }
        break;
    default:
        ESP_LOGE(TAG, "   Send failed! seq=%lu", (unsigned long)seq);
        if (seq) smp_notify_ui_delivery_status(seq, MSG_STATUS_FAILED, slot);
        if (what == OUTBOX_TOLD_FULL) smp_notify_ui_status("Too many messages wait to be sent: not sent");
        break;
    }
}

static int64_t own_now_ms(void) { return esp_timer_get_time() / 1000; }
static int64_t own_unix(void) { return (int64_t)time(NULL); }
static int own_active(int slot)
{
    if (contact_unreadable(slot)) return -1;
    return slot >= 0 && slot < MAX_CONTACTS && contacts_db.contacts && contacts_db.contacts[slot].active;
}

static const outbox_ops_t s_ops = {
    .send = own_send,
    .line = own_line,
    .note = own_note,
    .done = own_done,
    .refused = own_refused,
    .told = own_told,
    .new_msg_id = chat_rx_new_msg_id,
    .now_ms = own_now_ms,
    .unix_time = own_unix,
    .contact_active = own_active,
};

void own_msg_start(void)
{
    outbox_set_ops(&s_ops);
    outbox_load();
}

bool own_msg_lines(void)
{
    return outbox_lines();
}

void own_msg_check(int slot, history_message_t *m, int n)
{
    for (int i = 0; m && i < n; i++) {
        /* a file says itself what becomes of it (sg_outfile.c) */
        if (m[i].direction != HISTORY_DIR_SENT || m[i].delivery_status != HISTORY_STATUS_PENDING ||
            (m[i].flags & HISTORY_FLAG_INFO_REC) || outbox_has(slot, m[i].msg_id)) {
            continue;
        }
        uint8_t st = HISTORY_STATUS_FAILED;
        went_t *w = went_load();
        int k = went_find(w, m[i].msg_id);
        if (k >= 0) st = w->e[k].st;
        heap_caps_free(w);
        if (k >= 0) ESP_LOGI(TAG, "contact [%d]: a message went while its card was out", slot);
        else ESP_LOGW(TAG, "contact [%d]: a message waits in the chat only, marked as not sent", slot);
        if (m[i].msg_id[0]) smp_history_update_by_id((uint8_t)slot, m[i].msg_id, set_status, &st);
        m[i].delivery_status = st;
    }
}
