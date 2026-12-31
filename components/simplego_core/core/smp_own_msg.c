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
#include "sdkconfig.h"

#include <stdio.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "sodium.h"

#if CONFIG_SIMPLEGO_FILES
#include "sg_outfile.h"
#endif
#include "sg_stamp.h"
#include "sg_transport_core.h"  /* sg_core_slot_generation */
#include "smp_chat_rx.h"        /* chat_rx_new_msg_id */
#include "smp_contacts.h"
#include "smp_handshake.h"      /* handshake_get_last_msg_id */
#include "smp_history.h"
#include "smp_msg_act.h"
#include "smp_outbox.h"
#include "smp_storage.h"
#include "smp_tasks.h"

static const char *TAG = "SMP_APP";

/* Append an own text; start: the chip's start that ts counts from, if it is
 * no time yet. False: not on the card */
static bool line_add(int slot, const char *text, const char *msg_id, uint8_t status, int64_t ts,
                     uint32_t start, const outbox_extra_t *x)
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
    h->clock_start = sg_stamp_unset(ts) ? start : 0;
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

typedef struct {
    outbox_line_t line;
    int64_t ts;
} look_t;

static bool look(history_message_t *m, void *ctx)
{
    look_t *l = ctx;
    if (m->flags & HISTORY_FLAG_REMOVED) l->line = OUTBOX_LINE_REMOVED;
    else l->line = m->delivery_status == HISTORY_STATUS_PENDING ? OUTBOX_LINE_WAITS : OUTBOX_LINE_DONE;
    l->ts = m->timestamp;
    return false;                               /* only read */
}

/* Phone 38b: a line that was written before the clock was set gets its
 * time: *ctx, or (NULL) what its own stamp says now */
static bool s_timed;            /* since the last own_msg_clock() */
static bool set_time(history_message_t *m, void *ctx)
{
    int64_t ts = ctx ? *(const int64_t *)ctx : sg_stamp_real(m->timestamp, m->clock_start);
    if (!sg_stamp_unset(m->timestamp) || sg_stamp_unset(ts)) return false;
    m->timestamp = ts;
    m->clock_start = 0;
    s_timed = true;
    return true;
}

esp_err_t own_msg_time(int slot, const char *msg_id, int64_t ts)
{
    return smp_history_update_by_id((uint8_t)slot, msg_id, set_time, sg_stamp_unset(ts) ? NULL : &ts);
}

static outbox_send_t own_send(int slot, const char *text, const char *msg_id, const outbox_extra_t *x)
{
    switch (msg_act_send_text(slot, text, msg_id, x)) {
    case PEER_SEND_OK:            return OUTBOX_SEND_OK;
    case PEER_SEND_NO_CONNECTION: return OUTBOX_SEND_NO_CONNECTION;
    default:                      return OUTBOX_SEND_FAILED;
    }
}

static outbox_line_t own_line(int slot, const outbox_msg_t *m)
{
    look_t l = { OUTBOX_LINE_NONE, 0 };
    /* session 0: the time was given to it when the clock was set (Phone 38b).
     * A younger message may have an older one, it must not end the look: the
     * message would get a second line */
    esp_err_t err = smp_history_look_own((uint8_t)slot, m->msg_id, m->session ? m->timestamp : 0, look, &l);
    if (err == ESP_ERR_NOT_FOUND) return OUTBOX_LINE_NONE;
    if (err != ESP_OK) return OUTBOX_LINE_ERR;
    if (sg_stamp_unset(l.ts) && !sg_stamp_unset(m->timestamp) && own_msg_time(slot, m->msg_id, m->timestamp) != ESP_OK)
        return OUTBOX_LINE_ERR;
    return l.line;
}

static bool own_note(int slot, const outbox_msg_t *m)
{
    return line_add(slot, m->text, m->msg_id, HISTORY_STATUS_PENDING, m->timestamp,
                    sg_stamp_start_of(m->session), &m->extra);
}

/* Phone 38b: lines without a time whose message is not in the outbox any
 * more. The newest CLK_MAX of them; an older one gets its time when its chat
 * is opened (own_msg_check). */
#define CLK_KEY "own_clk"
#define CLK_MAX 48
#define CLK_AGAIN_MS 30000
typedef struct {
    uint8_t version, n;
    struct {
        uint8_t slot;
        char id[OUTBOX_ID_MAX];
    } e[CLK_MAX];
} clk_t;
static bool s_clk_any;          /* there may be some */
static bool s_clk_looked;       /* the outbox was looked through since the clock is set */
static int64_t s_clk_next_ms;

/* NULL: no memory, or the record does not read now: it stays */
static clk_t *clk_load(void)
{
    clk_t *c = heap_caps_calloc(1, sizeof(*c), MALLOC_CAP_SPIRAM);
    size_t n = 0;
    if (!c) return NULL;
    esp_err_t err = smp_storage_load_blob(CLK_KEY, c, sizeof(*c), &n);
    if (err != ESP_OK && smp_storage_exists(CLK_KEY)) {
        heap_caps_free(c);
        return NULL;
    }
    if (err != ESP_OK || n != sizeof(*c) || c->version != 1 || c->n > CLK_MAX) {
        memset(c, 0, sizeof(*c));
        c->version = 1;
    }
    return c;
}

static bool clk_save(const clk_t *c)
{
    if (c->n) return smp_storage_save_blob_sync(CLK_KEY, c, sizeof(*c)) == ESP_OK;
    return !smp_storage_exists(CLK_KEY) || smp_storage_delete(CLK_KEY) == ESP_OK;
}

static void clk_take(clk_t *c, int i)
{
    c->n--;
    memmove(&c->e[i], &c->e[i + 1], (size_t)(c->n - i) * sizeof(c->e[0]));
    memset(&c->e[c->n], 0, sizeof(c->e[0]));
}

bool own_msg_later(int slot, const char *msg_id)
{
    clk_t *c = clk_load();
    if (!c) return false;
    bool ok = false;
    for (int i = 0; i < c->n && !ok; i++) ok = c->e[i].slot == slot && strcmp(c->e[i].id, msg_id) == 0;
    if (!ok) {
        if (c->n == CLK_MAX) clk_take(c, 0);
        c->e[c->n].slot = (uint8_t)slot;
        snprintf(c->e[c->n].id, sizeof(c->e[0].id), "%s", msg_id);
        c->n++;
        ok = clk_save(c);
    }
    if (ok) s_clk_any = true;
    heap_caps_free(c);
    return ok;
}

static int own_active(int slot);

/* the lines of the list; false: not all of them now */
static bool clk_run(void)
{
    clk_t *c = clk_load();
    if (!c) return false;
    int had = c->n, i = 0;
    while (i < c->n) {
        esp_err_t err = own_active(c->e[i].slot) == 0 ? ESP_ERR_NOT_FOUND : own_msg_time(c->e[i].slot, c->e[i].id, 0);
        /* not there: the chat was cleared, or it is on another card, then
         * it gets its time when it is back and its chat is opened */
        if (err == ESP_OK || err == ESP_ERR_NOT_FOUND) clk_take(c, i);
        else i++;
    }
    bool ok = had == c->n || clk_save(c);
    if (had != c->n) ESP_LOGI(TAG, "the clock is set: %d message(s) got their time", had - c->n);
    ok = ok && c->n == 0;
    heap_caps_free(c);
    return ok;
}

bool own_msg_clock(void)
{
    if (sg_wall_now() <= 0) {
        s_clk_looked = false;
    } else if (esp_timer_get_time() / 1000 >= s_clk_next_ms) {
        if (!s_clk_looked) {
            s_clk_looked = true;
            outbox_lines();         /* a chat that does not take it is tried again there */
        }
        if (s_clk_any) {
            s_clk_any = !clk_run();
            if (s_clk_any) s_clk_next_ms = esp_timer_get_time() / 1000 + CLK_AGAIN_MS;
        }
    }
    bool any = s_timed;
    s_timed = false;
    return any;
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

static bool only_look(history_message_t *m, void *ctx)
{
    (void)m;
    (void)ctx;
    return false;                       /* only whether it is there */
}

bool own_msg_refused(int slot, const char *text, const outbox_extra_t *x, int64_t written, char *id)
{
    /* survives a restart with the failed mark */
    if (own_active(slot) <= 0) return true;
    int64_t ts = sg_stamp_real(written, sg_stamp_start());
    /* written again only when the chat says it is not there: while it cannot
     * be read, a half-written one would be doubled */
    esp_err_t there = id[0] ? smp_history_update_by_id((uint8_t)slot, id, only_look, NULL) : ESP_ERR_NOT_FOUND;
    if (there != ESP_OK && there != ESP_ERR_NOT_FOUND) return false;
    bool ok = there == ESP_OK;
    if (!ok) {
        if (!id[0]) chat_rx_new_msg_id(id);
        ok = line_add(slot, text, id, HISTORY_STATUS_FAILED, ts, sg_stamp_start(), x);
    }
    /* a line without a time gets it later, by its name */
    if (ok && sg_stamp_unset(ts) && id[0]) own_msg_later(slot, id);
    return ok;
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
    .later = own_msg_later,
    .told = own_told,
    .new_msg_id = chat_rx_new_msg_id,
    .now_ms = own_now_ms,
    .contact_active = own_active,
    .contact_gen = sg_core_slot_generation,
};

void own_msg_start(void)
{
    outbox_set_ops(&s_ops);
    s_clk_any = smp_storage_exists(CLK_KEY);
}

bool own_msg_lines(void)
{
    if (sg_wall_now() > 0) s_clk_looked = true;     /* own_msg_clock() need not */
    return outbox_lines();
}

/* a file that waits gets its time from its queue (sg_outfile.c) */
static bool in_file_queue(int slot, const char *msg_id)
{
#if CONFIG_SIMPLEGO_FILES
    sg_outfile_info_t f;
    return sg_outfile_get(slot, msg_id, &f);
#else
    (void)slot; (void)msg_id;
    return false;
#endif
}

/* Phone 38b: no time yet, or no list says so (another card, an older
 * firmware): the chat is open, so it gets one now. What waits gets it with
 * its record. */
static void check_time(int slot, history_message_t *m)
{
    if (m->direction == HISTORY_DIR_SENT && m->msg_id[0] && sg_wall_now() > 0 && !outbox_has(slot, m->msg_id) &&
        !in_file_queue(slot, m->msg_id) && own_msg_time(slot, m->msg_id, 0) == ESP_OK) {
        m->timestamp = sg_stamp_real(m->timestamp, m->clock_start);
        m->clock_start = 0;
    }
    if (sg_stamp_unset(m->timestamp)) m->timestamp = 0;     /* the screen shows none, never 1970 */
}

void own_msg_check(int slot, history_message_t *m, int n)
{
    for (int i = 0; m && i < n; i++) {
        if (sg_stamp_unset(m[i].timestamp)) check_time(slot, &m[i]);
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
