/**
 * SimpleGo - smp_chat_rx.c
 * The device's side of the chat messages a contact sends (see
 * smp_chat_rx.h). The decoding itself is in smp_chat.c.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#include "smp_chat_rx.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "sodium.h"

#include "smp_chat.h"
#include "xftp_rx.h"
#include "smp_contact_hs.h"
#include "smp_contacts.h"
#include "sg_entropy.h"
#include "smp_history.h"
#include "smp_peer.h"
#include "smp_storage.h"
#include "smp_tasks.h"
#include "smp_types.h"
#include "smp_timed.h"      // Phone 18s: disappearing messages
#include "sg_app_payload_int.h" // Phone 27: App payloads
#include "sg_info_int.h"    // Phone 24d: info records

static const char *TAG = "CHAT_RX";

static void *psram_alloc(size_t n)
{
    return heap_caps_malloc(n, MALLOC_CAP_SPIRAM);
}

static void psram_free(void *p)
{
    heap_caps_free(p);
}

void chat_rx_init(void)
{
    /* A large profile parses into many small nodes: keep them out of the
     * internal heap */
    smp_chat_set_allocator(psram_alloc, psram_free);
}

bool chat_rx_new_msg_id(char out[17])
{
    uint8_t id[12];
    if (sg_entropy_fill(id, sizeof(id)) != SG_ENTROPY_OK) {
        out[0] = '\0';
        return false;
    }
    sodium_bin2base64(out, 17, id, sizeof(id), sodium_base64_VARIANT_URLSAFE_NO_PADDING);
    return true;
}

/* ============================================================
 * Helpers
 * ============================================================ */

/* Copy UTF-8 text into dst (cap bytes with NUL): control characters
 * become spaces, a cut never splits a character. */
static void copy_clean(char *dst, size_t cap, const char *src)
{
    size_t o = 0;
    const unsigned char *s = (const unsigned char *)(src ? src : "");
    while (*s) {
        size_t n = 1;
        if (*s >= 0xF0) n = 4;
        else if (*s >= 0xE0) n = 3;
        else if (*s >= 0xC0) n = 2;
        if (o + n >= cap) break;
        for (size_t i = 0; i < n; i++) {
            if (!s[i]) { dst[o] = '\0'; return; }
        }
        if (n == 1 && *s < 0x20) {
            dst[o++] = ' ';
        } else {
            memcpy(&dst[o], s, n);
            o += n;
        }
        s += n;
    }
    dst[o] = '\0';
}

/* When a received message was sent: the relay's time stamp, taken as the
 * message arrived there (rcvMsgBody in simplex-messaging.md). The own clock
 * counts when there is none, or one that cannot be: before 2022, or later
 * than now. */
#define TS_FIRST 1640995200
static int64_t rx_time(const smp_rx_meta_t *rx)
{
    int64_t now = (int64_t)time(NULL);
    if (!rx || rx->ts < TS_FIRST) return now;
    return now >= TS_FIRST && rx->ts > now ? now : rx->ts;
}

/* the message being handled: whose, what the relay says, which part of it */
typedef struct {
    int idx;
    const smp_rx_meta_t *rx;
    uint16_t no;
} part_t;

/* A message or a device line: into the chat's history, then on the screen.
 * ev: the chat event of a message (Phone 23b: its quote and forwarded
 * mark), NULL for a device line. True: it is stored, now or before the cut
 * that made the relay deliver it again. */
static bool store_received(const part_t *p, const char *text, const char *msg_id, uint8_t flags, int32_t ttl,
                           const chat_event_t *ev)
{
    int idx = p->idx;
    const smp_rx_meta_t *rx = p->rx;
    if (rx && rx->relay_id_len) {
        int there = smp_history_has_relay((uint8_t)idx, rx->relay_id, rx->relay_id_len, p->no);
        if (there < 0) return false;
        if (there) {
            ESP_LOGI(TAG, "A message of contact [%d] is in the chat already", idx);
            return ttl <= 0 || !msg_id || timed_note(idx, msg_id, ttl, 0) != TIMED_NOT_STORED;
        }
    }
    history_message_t *m = heap_caps_calloc(1, sizeof(*m), MALLOC_CAP_SPIRAM);
    if (!m) {
        ESP_LOGE(TAG, "No memory for a message of contact [%d]", idx);
        return false;
    }
    m->direction = HISTORY_DIR_RECEIVED;
    m->timestamp = rx_time(rx);
    m->flags = flags;
    size_t len = strlen(text);
    if (len > HISTORY_MAX_TEXT - 1) len = HISTORY_MAX_TEXT - 1;
    memcpy(m->text, text, len);
    m->text_len = (uint16_t)len;
    if (msg_id && strlen(msg_id) < HISTORY_MSG_ID_MAX) {
        strcpy(m->msg_id, msg_id);
    }
    if (rx) {
        m->relay_id_len = rx->relay_id_len;
        memcpy(m->relay_id, rx->relay_id, sizeof(m->relay_id));
        m->relay_no = p->no;
    }
    /* Phone 18s: a disappearing message (with an id to find it again): its
     * timer starts when it is read */
    if (ttl > 0 && m->msg_id[0]) m->ttl = ttl;
    if (ev && ev->forwarded) m->flags |= HISTORY_FLAG_FORWARDED;
    if (ev && ev->quote_id && strlen(ev->quote_id) < HISTORY_MSG_ID_MAX) {
        /* the quote as the sender wrote it; "sent" is the sender's view */
        strcpy(m->quote_id, ev->quote_id);
        m->quote_dir = ev->quote_sent ? HISTORY_DIR_RECEIVED : HISTORY_DIR_SENT;
        copy_clean(m->quote_text, sizeof(m->quote_text), ev->quote_text);
    }
    bool ok = smp_history_append((uint8_t)idx, m) == ESP_OK;
    if (ok) {
        if (flags & HISTORY_FLAG_INFO_REC) {
            /* the event carries words: the English line */
            sg_info_t *info = heap_caps_malloc(sizeof(*info), MALLOC_CAP_SPIRAM);
            char line[sizeof(((sg_event_t *)0)->text)];
            line[0] = '\0';
            if (info && sg_info_parse(m->text, m->text_len, info)) sg_info_format_en(info, line, sizeof(line));
            if (info) {
                sodium_memzero(info, sizeof(*info));
                heap_caps_free(info);
            }
            smp_notify_ui_message(line, false, 0, idx);
            sodium_memzero(line, sizeof(line));
        } else {
            smp_notify_ui_message(m->text, false, 0, idx);
        }
        /* not stored: the message comes again and is known then */
        if (m->ttl > 0 && timed_note(idx, m->msg_id, m->ttl, 0) == TIMED_NOT_STORED) ok = false;
        smp_history_show_new(idx);
    } else {
        ESP_LOGE(TAG, "A message of contact [%d] was not stored: it stays at the relay", idx);
    }
    sodium_memzero(m, sizeof(*m));
    heap_caps_free(m);
    return ok;
}

/* ============================================================
 * Changes to stored messages
 * ============================================================ */

typedef struct {
    const char *text;
    char reaction;
    bool add;
} change_t;

static bool apply_update(history_message_t *m, void *ctx)
{
    const change_t *c = ctx;
    /* The peer edits only its own messages, not deleted ones, not one the
     * user removed from the chat here and (as simplex-chat) not forwarded
     * ones */
    if (m->direction != HISTORY_DIR_RECEIVED ||
        (m->flags & (HISTORY_FLAG_DELETED | HISTORY_FLAG_FORWARDED | HISTORY_FLAG_REMOVED)))
        return false;
    const char *text = c->text;
    char plain[CHAT_APP_TEXT_MAX + 1];
    if (m->flags & HISTORY_FLAG_PLAIN) {
        /* it stays what it is: short and plain (Apps 19) */
        if (!smp_chat_app_text(text, plain)) return false;
        text = plain;
    }
    size_t len = strlen(text);
    if (len > HISTORY_MAX_TEXT - 1) len = HISTORY_MAX_TEXT - 1;
    if ((m->flags & HISTORY_FLAG_EDITED) && len == m->text_len && memcmp(m->text, text, len) == 0) return false;
    sodium_memzero(m->text, sizeof(m->text));
    memcpy(m->text, text, len);
    m->text_len = (uint16_t)len;
    m->flags |= HISTORY_FLAG_EDITED;
    return true;
}

static bool apply_delete(history_message_t *m, void *ctx)
{
    (void)ctx;
    if (m->direction != HISTORY_DIR_RECEIVED || (m->flags & (HISTORY_FLAG_DELETED | HISTORY_FLAG_REMOVED))) return false;
    sodium_memzero(m->text, sizeof(m->text));
    m->text_len = 0;
    m->reactions[0] = '\0';
    m->own_reactions[0] = '\0';
    sodium_memzero(m->quote_text, sizeof(m->quote_text));
    m->quote_id[0] = '\0';
    m->flags = (uint8_t)((m->flags & HISTORY_FLAG_INFO) | HISTORY_FLAG_DELETED);
    return true;
}

static bool apply_react(history_message_t *m, void *ctx)
{
    const change_t *c = ctx;
    if (m->flags & (HISTORY_FLAG_DELETED | HISTORY_FLAG_REMOVED)) return false;
    char *at = strchr(m->reactions, c->reaction);
    size_t n = strlen(m->reactions);
    if (c->add) {
        if (at || n + 1 >= HISTORY_REACT_MAX) return false;
        m->reactions[n] = c->reaction;
        m->reactions[n + 1] = '\0';
    } else {
        if (!at) return false;
        memmove(at, at + 1, strlen(at + 1) + 1);
    }
    return true;
}

/* 1: done or nothing to do, 0: no message with this id, -1: not stored,
 * ask again */
static int change_stored(int idx, const char *ref_id, history_update_fn fn,
                         change_t *c, const char *what)
{
    esp_err_t err = fn == apply_delete ? smp_history_remove_by_id((uint8_t)idx, ref_id, fn, c)
                                       : smp_history_update_by_id((uint8_t)idx, ref_id, fn, c);
    if (err == ESP_ERR_NOT_FOUND) {
        ESP_LOGW(TAG, "%s for a message contact [%d] has not stored", what, idx);
        return 0;
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "%s for contact [%d] not stored: %s", what, idx, esp_err_to_name(err));
        return -1;
    }
    ESP_LOGI(TAG, "%s applied for contact [%d]", what, idx);
    /* The open chat shows it: reload it from the history */
    if (smp_get_active_contact() == idx && !smp_history_show_new(idx)) {
        smp_request_load_history(idx);
    }
    return 1;
}

/* ============================================================
 * Profile
 * ============================================================ */

/* false: not stored, ask again */
static bool set_peer_name(int idx, const char *display_name, bool handshake)
{
    if (idx < 0 || idx >= MAX_CONTACTS || !contacts_db.contacts[idx].active) return true;
    char name[sizeof(contacts_db.contacts[0].name)], old[sizeof(name)];
    copy_clean(name, sizeof(name), display_name);
    if (!name[0]) return true;

    contact_t *c = &contacts_db.contacts[idx];
    bool changed = strcmp(c->name, name) != 0;
    if (changed) {
        memcpy(old, c->name, sizeof(old));
        memcpy(c->name, name, sizeof(c->name));
        if (!save_contact_single(idx) && !handshake) {
            memcpy(c->name, old, sizeof(c->name));
            return false;
        }
        ESP_LOGI(TAG, "Contact [%d] name updated from the peer's profile", idx);
    }
    if (handshake) {
        smp_notify_ui_status("Name received!");
        smp_notify_ui_contact(name);
        smp_notify_ui_connect_name(idx, name);
    } else if (changed && smp_get_active_contact() == idx) {
        smp_notify_ui_contact(name);
    }
    sodium_memzero(name, sizeof(name));
    return true;
}

/* ============================================================
 * Calls
 * ============================================================ */

static bool call_id_ok(const char *id)
{
    if (!id || !id[0] || strlen(id) > 64) return false;
    for (const char *p = id; *p; p++) {
        char ch = *p;
        bool ok = (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
                  (ch >= '0' && ch <= '9') || ch == '+' || ch == '/' ||
                  ch == '=' || ch == '-' || ch == '_';
        if (!ok) return false;
    }
    return true;
}

/* The device has no calls: end the call so the caller's app stops ringing */
static void decline_call(int idx, const char *call_id)
{
    if (!call_id_ok(call_id)) {
        ESP_LOGW(TAG, "Call from contact [%d] without a usable call id, not declined", idx);
        return;
    }
    char msg_id[17];
    if (!chat_rx_new_msg_id(msg_id)) {
        ESP_LOGE(TAG, "no random bytes: call decline aborted");
        return;
    }
    char json[160];
    int n = snprintf(json, sizeof(json),
                     "M{\"v\":\"1-16\",\"msgId\":\"%s\",\"event\":\"x.call.end\","
                     "\"params\":{\"callId\":\"%s\"}}", msg_id, call_id);
    if (n <= 0 || n >= (int)sizeof(json)) return;
    bool ok = peer_send_raw_agent_msg(&contacts_db.contacts[idx], (const uint8_t *)json, n,
                                      "x.call.end");
    ESP_LOGI(TAG, "Call from contact [%d] declined: %s", idx, ok ? "sent" : "send failed");
}

/* ============================================================
 * Events
 * ============================================================ */

typedef struct {
    part_t part;
    chat_rx_out_t *out;
    bool handshake;   /* the confirmation's connInfo */
    bool failed;      /* a part was not stored: the rest waits for the next delivery */
} rx_ctx_t;

/* The message that was not stored as a whole, and how many of its parts
 * were handled: in the same run they are not handled again (an App would
 * get its payload at every try while the card fails) */
static struct {
    int idx;
    uint8_t id_len;
    uint8_t id[HISTORY_RELAY_ID_MAX];
    uint16_t done;
} s_tried;

static bool tried_same(const part_t *p)
{
    return p->rx && p->rx->relay_id_len && s_tried.idx == p->idx && s_tried.id_len == p->rx->relay_id_len &&
           memcmp(s_tried.id, p->rx->relay_id, s_tried.id_len) == 0;
}

/* one part of a message; false: not stored */
static bool one_event(const chat_event_t *ev, rx_ctx_t *rx)
{
    const part_t *p = &rx->part;
    int idx = p->idx;
    switch (ev->type) {
    case CHAT_EV_TEXT: {
        if (rx->handshake) return true;
        unsigned n_bytes = (unsigned)strlen(ev->text);
        ESP_LOGI(TAG, "Message from contact [%d]: %u bytes (not logged)", idx, n_bytes);
        return store_received(p, ev->text, ev->msg_id, 0, ev->ttl, ev);
    }

    case CHAT_EV_FILE: {
        if (rx->handshake) return true;
        char *line = heap_caps_malloc(HISTORY_MAX_TEXT, MALLOC_CAP_SPIRAM);
        if (!line) return false;
        const char *ct = ev->content_type ? ev->content_type : "";
        sg_info_file_t rec = {
            .name = ev->name,
            .size = ev->size,
            .caption = ev->text,
            .kind = strcmp(ct, "image") == 0 || strcmp(ct, "voice") == 0 || strcmp(ct, "video") == 0 ? ct : "file",
            .duration = ev->duration,
        };
        sg_info_file_record(line, HISTORY_MAX_TEXT, &rec);
        ESP_LOGI(TAG, "File offered by contact [%d]", idx);
        bool ok = store_received(p, line, ev->msg_id, HISTORY_FLAG_INFO | HISTORY_FLAG_INFO_REC, ev->ttl, ev);
        sodium_memzero(line, HISTORY_MAX_TEXT);
        heap_caps_free(line);
        /* an XFTP file: kept for a download (sg_xftp.h) */
        return ok && xftp_rx_on_chat_event(idx, ev) != XFTP_RX_KEEP;
    }

    case CHAT_EV_APP: {
        /* Phone 27: to the App that registered the ID, and then nothing of
         * it is in the chat. Apps 19: nobody takes it: its own text stands
         * there instead, the fixed one never */
        if (rx->handshake) return true;
        app_rx_t got = app_payload_received(idx, ev->app_id, ev->app_data, ev->app_data_len);
        if (got != APP_RX_NOBODY) return got == APP_RX_TAKEN;
        char text[CHAT_APP_TEXT_MAX + 1];
        bool ok = smp_chat_app_text(ev->text, text) == 0 ||
                  store_received(p, text, ev->msg_id, HISTORY_FLAG_PLAIN, ev->ttl, ev);
        sodium_memzero(text, sizeof(text));
        return ok;
    }

    case CHAT_EV_FILE_DESCR:
    case CHAT_EV_FILE_CANCEL:
        return rx->handshake || xftp_rx_on_chat_event(idx, ev) != XFTP_RX_KEEP;

    case CHAT_EV_UPDATE: {
        change_t c = { .text = ev->text };
        int r = change_stored(idx, ev->ref_id, apply_update, &c, "Edit");
        /* the message is not here (the chat was cleared, or it could not be
         * read): its new text comes as a message, as simplex-chat has it */
        if (r == 0 && ev->app_content) return true;     /* an App took it, or it had nothing to show */
        if (r == 0) return store_received(p, ev->text, ev->ref_id, HISTORY_FLAG_EDITED, 0, NULL);
        return r > 0;
    }

    case CHAT_EV_DELETE:
        return change_stored(idx, ev->ref_id, apply_delete, NULL, "Deletion") >= 0;

    case CHAT_EV_REACT: {
        change_t c = { .reaction = ev->reaction, .add = ev->add };
        return change_stored(idx, ev->ref_id, apply_react, &c, ev->add ? "Reaction" : "Reaction removal") >= 0;
    }

    case CHAT_EV_PROFILE:
        return set_peer_name(idx, ev->name, rx->handshake);

    case CHAT_EV_CALL:
        if (rx->handshake) return true;
        ESP_LOGI(TAG, "Call from contact [%d]", idx);
        if (!store_received(p, "C", ev->msg_id, HISTORY_FLAG_INFO | HISTORY_FLAG_INFO_REC, 0, NULL)) return false;
        if (rx->out && call_id_ok(ev->call_id) && rx->out->ncalls < CHAT_RX_CALLS)
            snprintf(rx->out->calls[rx->out->ncalls++], sizeof(rx->out->calls[0]), "%s", ev->call_id);
        return true;

    case CHAT_EV_GROUP_INV: {
        if (rx->handshake) return true;
        char line[2 + SG_INFO_NAME_MAX];
        line[0] = 'G';
        sg_info_param(line, 1, sizeof(line), contacts_db.contacts[idx].name, false);
        ESP_LOGI(TAG, "Group invitation from contact [%d]", idx);
        bool ok = store_received(p, line, ev->msg_id, HISTORY_FLAG_INFO | HISTORY_FLAG_INFO_REC, 0, NULL);
        sodium_memzero(line, sizeof(line));
        return ok;
    }

    case CHAT_EV_CONTACT_DEL:
        /* The peer deleted the contact (it deletes its queues next) */
        smp_contact_problem(idx, CONTACT_HS_PEER_GONE, NULL);
        return true;

    case CHAT_EV_IGNORED:
    default:
        ESP_LOGD(TAG, "Event %s from contact [%d] ignored", ev->event, idx);
        return true;
    }
}

static void on_event(const chat_event_t *ev, void *vctx)
{
    rx_ctx_t *rx = vctx;
    if (rx->failed) return;
    if (rx->out && smp_chat_wants_receipt(ev->type)) rx->out->receipt = true;
    /* handled at the last try; a call still has to be declined */
    bool done = tried_same(&rx->part) && rx->part.no < s_tried.done && ev->type != CHAT_EV_CALL;
    if (!done && !one_event(ev, rx)) rx->failed = true;
    else rx->part.no++;
}

bool chat_rx_msg_body(int contact_idx, const uint8_t *body, size_t len, const smp_rx_meta_t *meta, chat_rx_out_t *out)
{
    memset(out, 0, sizeof(*out));
    if (contact_idx < 0 || contact_idx >= MAX_CONTACTS) return true;
    rx_ctx_t rx = { .part = { .idx = contact_idx, .rx = meta }, .out = out };
    int n = smp_chat_decode(body, len, on_event, &rx);
    if (n < 0 && !rx.failed) {
        ESP_LOGW(TAG, "Message body of contact [%d] not readable (%u bytes)", contact_idx, (unsigned)len);
        if (!chat_rx_unreadable(contact_idx, meta)) rx.failed = true;
    } else if (n > 1) {
        ESP_LOGI(TAG, "Batch of %d messages from contact [%d]", n, contact_idx);
    }
    /* until the ratchet is stored too, the message may come again */
    if (meta && meta->relay_id_len) {
        s_tried.idx = contact_idx;
        s_tried.id_len = meta->relay_id_len;
        memcpy(s_tried.id, meta->relay_id, sizeof(s_tried.id));
        s_tried.done = rx.part.no;
    }
    return !rx.failed;
}

void chat_rx_after(int contact_idx, const chat_rx_out_t *out)
{
    for (int i = 0; i < out->ncalls; i++) decline_call(contact_idx, out->calls[i]);
}

/* the line of the message before, when that could not be read either: it
 * counts on */
typedef struct {
    const smp_rx_meta_t *rx;
    bool done;
} count_t;

static bool apply_count(history_message_t *m, void *ctx)
{
    count_t *c = ctx;
    if (!(m->flags & HISTORY_FLAG_INFO_REC) || m->text[0] != 'U' || m->direction != HISTORY_DIR_RECEIVED) return false;
    unsigned n = m->text_len > 2 ? (unsigned)strtoul(m->text + 2, NULL, 10) : 1;
    m->text_len = (uint16_t)snprintf(m->text, sizeof(m->text), "U%c%u", SG_INFO_SEP, n < 1 ? 2u : n + 1);
    m->timestamp = rx_time(c->rx);
    if (c->rx) {
        m->relay_id_len = c->rx->relay_id_len;
        memcpy(m->relay_id, c->rx->relay_id, sizeof(m->relay_id));
        m->relay_no = UINT16_MAX;
    }
    c->done = true;
    return true;
}

bool chat_rx_unreadable(int contact_idx, const smp_rx_meta_t *rx)
{
    if (contact_idx < 0 || contact_idx >= MAX_CONTACTS) return true;
    if (rx && rx->relay_id_len) {
        int there = smp_history_has_relay((uint8_t)contact_idx, rx->relay_id, rx->relay_id_len, UINT16_MAX);
        if (there) return there > 0;
    }
    count_t c = { .rx = rx };
    esp_err_t err = smp_history_update_last((uint8_t)contact_idx, apply_count, &c);
    if (err != ESP_OK && err != ESP_ERR_NOT_FOUND) return false;
    if (c.done) {
        smp_history_show_new(contact_idx);
        return true;
    }
    part_t p = { .idx = contact_idx, .rx = rx, .no = UINT16_MAX };
    return store_received(&p, "U", NULL, HISTORY_FLAG_INFO | HISTORY_FLAG_INFO_REC, 0, NULL);
}

void chat_rx_conn_info(int contact_idx, const uint8_t *info, size_t len)
{
    if (contact_idx < 0 || contact_idx >= MAX_CONTACTS) return;
    rx_ctx_t rx = { .part = { .idx = contact_idx }, .handshake = true };
    if (smp_chat_decode(info, len, on_event, &rx) < 0) {
        ESP_LOGW(TAG, "Profile of contact [%d] not readable (%u bytes)",
                 contact_idx, (unsigned)len);
    }
}

void chat_rx_info(int contact_idx, sg_info_type_t type)
{
    if (contact_idx < 0 || contact_idx >= MAX_CONTACTS) return;
    const char *rec = type == SG_INFO_RENEGOTIATED ? "R" : type == SG_INFO_RENEG_FAILED ? "N" : NULL;
    part_t p = { .idx = contact_idx };
    if (rec) store_received(&p, rec, NULL, HISTORY_FLAG_INFO | HISTORY_FLAG_INFO_REC, 0, NULL);
}

/* ============================================================
 * Display
 * ============================================================ */

static void codes_to_emoji(char *r)
{
    char out[HISTORY_REACT_MAX];
    size_t o = 0;
    out[0] = '\0';
    for (const char *c = r; *c; c++) {
        const char *e = smp_chat_reaction_emoji(*c);
        if (!e) e = "?";
        size_t n = strlen(e) + (o ? 1 : 0);
        if (o + n >= sizeof(out)) break;
        o += (size_t)snprintf(&out[o], sizeof(out) - o, "%s%s", o ? " " : "", e);
    }
    memcpy(r, out, o + 1);
}

void chat_rx_reactions_emoji(history_message_t *m)
{
    codes_to_emoji(m->reactions);
    codes_to_emoji(m->own_reactions);       /* Phone 23b */
}

void chat_rx_display_text(history_message_t *m)
{
    if (m->flags & HISTORY_FLAG_DELETED) {
        static const char del[] = "Message deleted";
        sodium_memzero(m->text, sizeof(m->text));
        memcpy(m->text, del, sizeof(del));
        m->text_len = sizeof(del) - 1;
        return;
    }
    if (m->flags & HISTORY_FLAG_INFO_REC) {
        /* the record in words (English) */
        sg_info_t *info = heap_caps_malloc(sizeof(*info), MALLOC_CAP_SPIRAM);
        if (info && sg_info_parse(m->text, m->text_len, info)) {
            sg_info_format_en(info, m->text, HISTORY_DISPLAY_TEXT);
            m->text_len = (uint16_t)strlen(m->text);
        }
        if (info) {
            sodium_memzero(info, sizeof(*info));
            heap_caps_free(info);
        }
    }
    char suffix[80];
    size_t s = 0;
    suffix[0] = '\0';
    if (m->flags & HISTORY_FLAG_FORWARDED) {
        s += (size_t)snprintf(&suffix[s], sizeof(suffix) - s, " (forwarded)");
    }
    if (m->flags & HISTORY_FLAG_EDITED) {
        s += (size_t)snprintf(&suffix[s], sizeof(suffix) - s, " (edited)");
    }
    if (m->reactions[0]) {
        s += (size_t)snprintf(&suffix[s], sizeof(suffix) - s, "  [");
        for (const char *r = m->reactions; *r && s < sizeof(suffix) - 8; r++) {
            s += (size_t)snprintf(&suffix[s], sizeof(suffix) - s, "%s%s",
                                  r == m->reactions ? "" : " ", smp_chat_reaction_mark(*r));
        }
        s += (size_t)snprintf(&suffix[s], sizeof(suffix) - s, "]");
    }
    if (!s) return;

    /* The bubble shows HISTORY_DISPLAY_TEXT bytes: shorten the text so the
     * marks stay visible, at a character boundary */
    size_t keep = m->text_len;
    size_t room = HISTORY_DISPLAY_TEXT - 1 - s;
    if (keep > room) {
        keep = room - 3;
        while (keep > 0 && ((unsigned char)m->text[keep] & 0xC0) == 0x80) keep--;
        memcpy(&m->text[keep], "...", 3);
        keep += 3;
    }
    memcpy(&m->text[keep], suffix, s + 1);
    m->text_len = (uint16_t)(keep + s);
}
