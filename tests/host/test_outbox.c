/* Host test (Phone 18t, Phone 38): the device's own messages on their way
 * to their contact's relay (components/simplego_core/state/smp_outbox.c).
 *
 * The outbox runs as on the device: outbox_put() for every typed
 * message, outbox_typed() and outbox_flush() once per App Task turn, outbox_connected() after
 * "Relay connected". Around it: the profile's records as an in-memory store
 * (smp_storage_*), the chat's lines, a peer that receives what is sent
 * and refuses to connect while the transport is down, a virtual clock.
 *
 * Checks: a message sent while the transport refuses to connect is
 * PENDING, it is sent once the connection is back, the peer receives it
 * once, and 5 messages keep their order; a restart (the RAM state gone,
 * the store kept) while messages wait sends them after the reconnect; the
 * 33rd waiting message is refused at once and visibly, the first 32 arrive;
 * a message that fails after it was encrypted is not kept; a deleted
 * contact's messages go; nothing waits in RAM only. Phone 38: nothing goes
 * out before its line is in the chat, one whose line cannot be marked is
 * not sent again, a removed one is not sent, and after a restart chat and
 * outbox agree. (Cuts between the single writes: cut/test_power_cut.c.)
 *
 * Build: see build.sh. Prints one line per case and PASS or FAIL. */
#include "smp_outbox.h"
#include "sg_stamp.h"
#include "nvs.h"
#include "smp_storage.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_fail;

static void check(bool ok, const char *name) {
    if (!name) {                    /* a rule that always holds */
        if (!ok) { printf("a rule of the callbacks is broken\n"); g_fail++; }
        return;
    }
    printf("%-62s %s\n", name, ok ? "ok" : "FAILED");
    if (!ok) g_fail++;
}

/* ---- the profile's records, in memory ---- */

#define KV_MAX 512
static struct { char key[16]; uint8_t *v; size_t n; } kv[KV_MAX];
static int kv_writes;
static bool kv_fail_writes;

static int kv_find(const char *k) {
    for (int i = 0; i < KV_MAX; i++) if (kv[i].v && strcmp(kv[i].key, k) == 0) return i;
    return -1;
}

bool smp_storage_exists(const char *key) { return kv_find(key) >= 0; }
bool smp_storage_gone(const char *key) { (void)key; return false; }

esp_err_t smp_storage_load_blob(const char *key, void *buf, size_t buf_len, size_t *out_len) {
    int i = kv_find(key);
    if (i < 0) return ESP_ERR_NVS_NOT_FOUND;
    if (kv[i].n > buf_len) return ESP_FAIL;
    memcpy(buf, kv[i].v, kv[i].n);
    if (out_len) *out_len = kv[i].n;
    return ESP_OK;
}

esp_err_t smp_storage_save_blob_sync(const char *key, const void *data, size_t len) {
    if (kv_fail_writes || len > SMP_STORAGE_MAX_BLOB_SIZE) return ESP_FAIL;
    int i = kv_find(key);
    if (i < 0) for (i = 0; i < KV_MAX && kv[i].v; i++) {}
    if (i >= KV_MAX) return ESP_FAIL;
    free(kv[i].v);
    kv[i].v = malloc(len);
    memcpy(kv[i].v, data, len);
    kv[i].n = len;
    snprintf(kv[i].key, sizeof(kv[i].key), "%s", key);
    kv_writes++;
    return ESP_OK;
}

esp_err_t smp_storage_delete(const char *key) {
    int i = kv_find(key);
    if (i < 0) return ESP_ERR_NOT_FOUND;
    free(kv[i].v);
    kv[i].v = NULL;
    return ESP_OK;
}

static int kv_count(void) {
    int n = 0;
    for (int i = 0; i < KV_MAX; i++) if (kv[i].v) n++;
    return n;
}

/* ---- the device around it ---- */

static int64_t g_now;               /* ms */
static bool g_link_up = true;       /* the contact's relay reachable */
static bool g_offline;              /* no main relay connection */
static bool g_fail_after_encrypt;   /* the next send fails after encryption */
static int g_active[SG_MAX_CONTACTS];

#define LOG_MAX 256
static struct { int slot; char text[64]; char id[OUTBOX_ID_MAX]; outbox_extra_t x; size_t len; uint32_t sum; } g_peer[LOG_MAX];

/* Phone 27: a long text is compared by its length and an FNV-1a sum */
static uint32_t fnv(const char *s) {
    uint32_t h = 2166136261u;
    for (; *s; s++) h = (h ^ (uint8_t)*s) * 16777619u;
    return h;
}
static int g_peer_n, g_tries;
static int g_sent_ev, g_pending_ev, g_failed_ev, g_full_ev, g_sent_waited;
static uint32_t g_last_sent_seq;
static int g_id_counter;

static outbox_extra_t g_pending_x;

/* the chat: one line per message, as the history keeps it */
enum { L_WAITS = 1, L_SENT, L_FAILED, L_REMOVED };
static struct { int slot, st; char id[OUTBOX_ID_MAX]; char text[24]; } g_line[LOG_MAX];
static int g_lines;
static bool g_card_out;             /* the card takes nothing and says nothing */
static bool g_card_fails_mark;      /* it does not take a changed line */

static int line_of(int slot, const char *id) {
    for (int i = g_lines - 1; i >= 0; i--)
        if (g_line[i].slot == slot && strcmp(g_line[i].id, id) == 0) return i;
    return -1;
}
static int line_text(const char *text) {
    for (int i = g_lines - 1; i >= 0; i--) if (strcmp(g_line[i].text, text) == 0) return i;
    return -1;
}
/* a contact is deleted: its chat goes with it */
static void chat_gone(int slot) {
    for (int i = 0; i < g_lines; i++) if (g_line[i].slot == slot) g_line[i].st = L_REMOVED;
}
static int lines_waiting(void) {
    int n = 0;
    for (int i = 0; i < g_lines; i++) n += g_line[i].st == L_WAITS;
    return n;
}

static outbox_send_t t_send(int slot, const char *text, const char *msg_id, const outbox_extra_t *x) {
    g_tries++;
    int l = line_of(slot, msg_id);
    check(l >= 0 && g_line[l].st == L_WAITS, NULL);         /* never before its line is there */
    if (!g_link_up) return OUTBOX_SEND_NO_CONNECTION;
    if (g_fail_after_encrypt) { g_fail_after_encrypt = false; return OUTBOX_SEND_FAILED; }
    if (g_peer_n < LOG_MAX) {
        g_peer[g_peer_n].slot = slot;
        snprintf(g_peer[g_peer_n].text, sizeof(g_peer[0].text), "%s", text);
        snprintf(g_peer[g_peer_n].id, sizeof(g_peer[0].id), "%s", msg_id);
        g_peer[g_peer_n].x = *x;
        g_peer[g_peer_n].len = strlen(text);
        g_peer[g_peer_n].sum = fnv(text);
        g_peer_n++;
    }
    return OUTBOX_SEND_OK;
}
static outbox_line_t t_line(int slot, const outbox_msg_t *m) {
    const char *id = m->msg_id;
    if (g_card_out) return OUTBOX_LINE_ERR;
    int l = line_of(slot, id);
    if (l < 0) return OUTBOX_LINE_NONE;
    return g_line[l].st == L_WAITS ? OUTBOX_LINE_WAITS : g_line[l].st == L_REMOVED ? OUTBOX_LINE_REMOVED : OUTBOX_LINE_DONE;
}
static bool line_put(int slot, const char *id, const char *text, int st) {
    if (g_card_out) return false;
    if (g_lines == LOG_MAX) { memmove(g_line, g_line + 1, sizeof(g_line) - sizeof(g_line[0])); g_lines--; }
    g_line[g_lines].slot = slot;
    g_line[g_lines].st = st;
    snprintf(g_line[g_lines].id, sizeof(g_line[0].id), "%s", id);
    snprintf(g_line[g_lines++].text, sizeof(g_line[0].text), "%.23s", text);
    return true;
}
static bool t_note(int slot, const outbox_msg_t *m) {
    check(line_of(slot, m->msg_id) < 0, NULL);              /* never twice */
    if (!line_put(slot, m->msg_id, m->text, L_WAITS)) return false;
    g_pending_x = m->extra;
    return true;
}
static bool t_done(int slot, const char *id, bool sent, bool waited) {
    int l = line_of(slot, id);
    if (g_card_out || g_card_fails_mark) return false;
    if (l >= 0) g_line[l].st = sent ? L_SENT : L_FAILED;
    if (sent && waited) g_sent_waited++;
    return l >= 0;
}
static bool t_later(int slot, const char *id) { (void)slot; (void)id; return true; }
static void t_told(int slot, uint32_t seq, outbox_told_t what) {
    (void)slot;
    switch (what) {
    case OUTBOX_TOLD_WAITS: g_pending_ev++; break;
    case OUTBOX_TOLD_SENT:  g_sent_ev++; g_last_sent_seq = seq; break;
    case OUTBOX_TOLD_FULL:  g_full_ev++;    /* fall through */
    default:                g_failed_ev++; break;
    }
}
static bool t_new_id(char out[OUTBOX_ID_MAX]) {
    snprintf(out, OUTBOX_ID_MAX, "id%014d", ++g_id_counter);
    return true;
}
static int64_t t_now(void) { return g_now; }
int64_t esp_timer_get_time(void) { return g_now * 1000; }
int64_t sg_wall_now(void) { return 1765000000 + g_now / 1000; }
uint32_t sg_stamp_host_start = 7, sg_stamp_host_runs;
static uint32_t g_gen[SG_MAX_CONTACTS];
static uint32_t t_gen(int slot) { return g_gen[slot]; }
static int t_active(int slot) { return slot >= 0 && slot < SG_MAX_CONTACTS && g_active[slot]; }

static const outbox_ops_t OPS = {
    .send = t_send, .line = t_line, .note = t_note, .done = t_done, .later = t_later, .told = t_told,
    .new_msg_id = t_new_id, .now_ms = t_now, .contact_active = t_active, .contact_gen = t_gen,
};

/* App Task turns (1 s each) */
static void turns(int n) {
    for (int i = 0; i < n; i++) {
        g_now += 1000;
        outbox_flush(g_offline);
    }
}

/* typed, stored by its task, then the App Task's turn */
static void type_x(int slot, uint32_t seq, const char *text, const outbox_extra_t *x, bool offline) {
    outbox_put(slot, g_gen[slot], seq, text, x, sg_stamp_now(), offline);
    outbox_typed(offline);
}
static void type(int slot, uint32_t seq, const char *text) { type_x(slot, seq, text, NULL, g_offline); }

static void reset_counts(void) {
    g_peer_n = g_tries = 0;
    g_sent_ev = g_pending_ev = g_failed_ev = g_full_ev = g_sent_waited = 0;
}

static int peer_count(int slot, const char *text) {
    int n = 0;
    for (int i = 0; i < g_peer_n; i++) if (g_peer[i].slot == slot && strcmp(g_peer[i].text, text) == 0) n++;
    return n;
}

int main(void) {
    outbox_set_ops(&OPS);
    outbox_load();
    g_active[3] = g_active[7] = 1;
    char t[32];

    /* 0. sent at once while the relay is there: stored first, nothing left */
    reset_counts();
    int w0 = kv_writes;
    type(3, 1, "hello");
    check(g_peer_n == 1 && g_sent_ev == 1 && g_pending_ev == 0 && outbox_count(3) == 0 && kv_writes > w0 &&
              kv_count() == 0 && g_line[line_text("hello")].st == L_SENT,
          "relay reachable: stored, sent at once, nothing left behind");

    /* 1. the transport refuses to connect: PENDING, then sent once, in order */
    reset_counts();
    g_link_up = false;
    for (int i = 1; i <= 5; i++) {
        snprintf(t, sizeof(t), "m%d", i);
        type(3, 10 + (uint32_t)i, t);
    }
    check(outbox_count(3) == 5 && g_pending_ev == 5 && g_failed_ev == 0 && g_peer_n == 0,
          "no connection: 5 messages PENDING, none failed");
    check(g_tries == 1, "no connection: only the first was tried, the rest queued behind");
    turns(120);                              /* still down: retries with a pause */
    int tries_down = g_tries;
    check(outbox_count(3) == 5 && tries_down >= 3 && tries_down <= 8,
          "still down for 2 min: kept, retried with a pause (5..60 s)");
    g_link_up = true;
    outbox_connected();                      /* "Relay connected" */
    turns(6);
    bool order = g_peer_n == 5;
    for (int i = 0; order && i < 5; i++) {
        snprintf(t, sizeof(t), "m%d", i + 1);
        order = strcmp(g_peer[i].text, t) == 0 && peer_count(3, t) == 1 && g_peer[i].id[0];
    }
    check(order && outbox_count(3) == 0 && g_sent_waited == 5,
          "connection back: all 5 sent once, oldest first, with their ids");
    check(g_last_sent_seq == 15, "the UI's numbers are kept in the same run");

    /* 2. a new message while older ones wait goes behind them */
    reset_counts();
    g_link_up = false;
    type(3, 20, "a");
    g_link_up = true;                        /* back before the next try */
    type(3, 21, "b");                        /* must not overtake "a" */
    check(g_peer_n == 0 && outbox_count(3) == 2, "a message behind a waiting one waits too");
    outbox_connected();
    turns(3);
    check(g_peer_n == 2 && strcmp(g_peer[0].text, "a") == 0 && strcmp(g_peer[1].text, "b") == 0,
          "and is sent after it");

    /* 3. offline (no main relay): stored without a try */
    reset_counts();
    g_offline = true;
    type(3, 30, "x1");
    type(7, 31, "y1");
    turns(30);
    check(g_tries == 0 && outbox_count(3) == 1 && outbox_count(7) == 1,
          "offline: stored without a try, no flush");

    /* 4. a restart while messages wait: the RAM state goes, the store stays */
    outbox_reset();
    check(outbox_count(3) == 0, "restart: nothing in RAM");
    outbox_set_ops(&OPS);
    outbox_load();
    check(outbox_count(3) == 1 && outbox_count(7) == 1, "restart: both waiting messages found again");
    g_offline = false;
    g_link_up = true;
    outbox_connected();
    turns(4);
    check(peer_count(3, "x1") == 1 && peer_count(7, "y1") == 1 && outbox_count(3) == 0 &&
          outbox_count(7) == 0, "restart: sent after the reconnect, once each");
    check(g_last_sent_seq == 0, "restart: the old UI numbers are not reused");

    /* 5. 33 messages while the Wi-Fi is off: the 33rd is refused at once */
    reset_counts();
    g_offline = true;
    for (int i = 1; i <= 33; i++) {
        snprintf(t, sizeof(t), "n%02d", i);
        type(3, 100 + (uint32_t)i, t);
    }
    check(outbox_count(3) == 32 && g_pending_ev == 32 && g_failed_ev == 1 && g_full_ev == 1,
          "33 while offline: 32 wait, the 33rd is refused at once (visible)");
    g_offline = false;
    outbox_connected();
    turns(40);
    bool all = g_peer_n == 32;
    for (int i = 0; all && i < 32; i++) {
        snprintf(t, sizeof(t), "n%02d", i + 1);
        all = strcmp(g_peer[i].text, t) == 0;
    }
    check(all && peer_count(3, "n33") == 0 && outbox_count(3) == 0,
          "back online: the 32 arrive once, in order; the 33rd never");

    /* 6. failed after encryption: not kept (today's handling) */
    reset_counts();
    g_fail_after_encrypt = true;
    type(3, 200, "enc");
    check(g_failed_ev == 1 && outbox_count(3) == 0, "failed after encryption: failed, not kept");
    g_link_up = false;
    type(3, 201, "p1");
    g_link_up = true;
    g_fail_after_encrypt = true;
    outbox_connected();
    turns(2);
    check(g_failed_ev == 2 && outbox_count(3) == 0, "a waiting one that fails after encryption: failed, dropped");

    /* 7. the store refuses the write: refused at once, never silently */
    reset_counts();
    g_link_up = false;
    kv_fail_writes = true;
    type(3, 300, "nostore");
    kv_fail_writes = false;
    check(g_failed_ev == 1 && g_pending_ev == 0 && outbox_count(3) == 0,
          "not stored: refused at once, not shown as pending");

    /* 8. a contact deleted while its messages wait */
    reset_counts();
    g_link_up = false;
    type(7, 400, "gone1");
    type(7, 401, "gone2");
    outbox_delete(7);
    chat_gone(7);
    g_link_up = true;
    outbox_connected();
    turns(3);
    check(outbox_count(7) == 0 && g_peer_n == 0, "contact deleted: its waiting messages go");
    g_link_up = false;
    type(7, 402, "late");
    g_active[7] = 0;                         /* deleted without outbox_delete */
    chat_gone(7);
    g_link_up = true;
    outbox_connected();
    turns(3);
    check(outbox_count(7) == 0 && g_peer_n == 0, "a contact no longer active: dropped, not sent");

    /* 9. Phone 23b: a reply and a forwarded message wait with what they
     * carry, also over a restart; a plain one next to them stays plain */
    reset_counts();
    g_active[7] = 1;
    g_offline = true;
    outbox_extra_t rx = { .quote_id = "RFNuN2tKVi81U2pSVE1jZw==" }, fx = { .forwarded = true };
    type_x(3, 500, "a reply", &rx, g_offline);
    check(g_pending_ev == 1 && strcmp(g_pending_x.quote_id, rx.quote_id) == 0 && !g_pending_x.forwarded,
          "reply offline: pending with its quoted id");
    type_x(3, 501, "fwd", &fx, g_offline);
    check(g_pending_ev == 2 && g_pending_x.forwarded && !g_pending_x.quote_id[0],
          "forward offline: pending with its mark");
    type(3, 502, "plain");
    check(g_pending_ev == 3 && !g_pending_x.forwarded && !g_pending_x.quote_id[0], "plain one: nothing extra");
    outbox_reset();
    outbox_set_ops(&OPS);
    outbox_load();
    g_offline = false;
    g_link_up = true;
    outbox_connected();
    turns(4);
    check(g_peer_n == 3 && strcmp(g_peer[0].text, "a reply") == 0 &&
          strcmp(g_peer[0].x.quote_id, rx.quote_id) == 0 && !g_peer[0].x.forwarded &&
          strcmp(g_peer[1].text, "fwd") == 0 && g_peer[1].x.forwarded && !g_peer[1].x.quote_id[0] &&
          strcmp(g_peer[2].text, "plain") == 0 && !g_peer[2].x.forwarded && !g_peer[2].x.quote_id[0],
          "after a restart: reply, forward, plain sent in order with what they carry");
    check(g_sent_waited == 3 && lines_waiting() == 0, "and their lines say so");
    reset_counts();
    type_x(7, 503, "now", &fx, false);
    check(g_peer_n == 1 && g_peer[0].x.forwarded && g_pending_x.forwarded && outbox_count(7) == 0,
          "a forward sent at once: marked, nothing left behind");

    /* 9. Phone 27: a long text waits whole; the waiting text of all
     * contacts is capped at OUTBOX_BYTES_MAX, past it refused visibly */
    reset_counts();
    g_offline = true;
    char *lt = malloc(SG_TEXT_MAX + 1);
    for (int i = 0; i < SG_TEXT_MAX; i++) lt[i] = (char)('A' + i % 26);
    lt[SG_TEXT_MAX] = '\0';
    type(3, 600, lt);
    check(outbox_count(3) == 1 && g_pending_ev == 1 && outbox_bytes() == SG_TEXT_MAX,
          "a text of SG_TEXT_MAX bytes waits whole");
    outbox_reset();
    outbox_set_ops(&OPS);
    outbox_load();
    check(outbox_bytes() == SG_TEXT_MAX, "restart: the waiting bytes are counted again");
    for (int k = 2; k <= 6; k++) type(3, 600 + (uint32_t)k, lt);
    check(outbox_count(3) == 5 && g_failed_ev == 1 && g_full_ev == 1 && outbox_bytes() == 5u * SG_TEXT_MAX,
          "the 6th long text would pass 64 KB of waiting text: refused at once, visibly");
    type(7, 610, "short");
    check(outbox_count(7) == 1 && outbox_bytes() == 5u * SG_TEXT_MAX + 5, "a short one still fits beside them");
    g_offline = false;
    g_link_up = true;
    outbox_connected();
    reset_counts();
    turns(10);
    int whole = 0;
    for (int i = 0; i < g_peer_n; i++)
        if (g_peer[i].slot == 3 && g_peer[i].len == SG_TEXT_MAX && g_peer[i].sum == fnv(lt)) whole++;
    check(whole == 5 && peer_count(7, "short") == 1 && outbox_bytes() == 0,
          "back online: the 5 long texts arrive whole (length and sum), the count is 0");
    {
        /* longer than a record holds: refused, never cut */
        char *over = malloc(OUTBOX_TEXT_MAX + 1);
        memset(over, 'o', OUTBOX_TEXT_MAX);
        over[OUTBOX_TEXT_MAX] = '\0';
        reset_counts();
        g_offline = true;
        type(3, 620, over);
        check(outbox_count(3) == 0 && g_failed_ev == 1 && g_pending_ev == 0 && outbox_bytes() == 0,
              "a text longer than a record: refused, nothing stored, nothing cut");
        g_offline = false;
        free(over);
    }
    free(lt);

    /* 10. Phone 38: the card takes no line */
    reset_counts();
    g_link_up = true;
    g_card_out = true;
    type(3, 700, "no card 1");
    type(3, 701, "no card 2");
    turns(120);
    check(g_tries == 0 && g_failed_ev == 0 && g_pending_ev == 2 && outbox_count(3) == 2,
          "the card takes no line: not sent, it waits");
    g_card_out = false;
    turns(65);
    check(g_peer_n == 2 && strcmp(g_peer[0].text, "no card 1") == 0 && strcmp(g_peer[1].text, "no card 2") == 0 &&
              line_text("no card 2") == line_text("no card 1") + 1 && outbox_count(3) == 0,
          "the card is back: their lines in order, then sent, once each");

    /* 11. it went out, but the card does not take the mark */
    reset_counts();
    g_card_fails_mark = true;
    type(3, 710, "no mark");
    type(3, 711, "behind it");
    turns(120);
    check(g_peer_n == 1 && g_sent_ev == 1 && outbox_count(3) == 2, "sent, the card does not take the mark: not sent again");
    type(7, 712, "another contact");
    check(peer_count(7, "another contact") == 1, "another contact's message goes out all the same");
    turns(65);
    g_card_fails_mark = false;
    turns(65);
    check(g_peer_n == 3 && peer_count(3, "behind it") == 1 && outbox_count(3) == 0 && outbox_count(7) == 0 &&
              g_line[line_text("no mark")].st == L_SENT && lines_waiting() == 0,
          "the card takes it again: marked, the one behind it goes out");

    /* 12. a restart: chat and outbox agree again */
    reset_counts();
    g_offline = true;
    type(3, 720, "has a line");
    type(3, 721, "lost its line");
    type(3, 722, "went out");
    type(3, 723, "was removed");
    int lost = line_text("lost its line");
    memset(&g_line[lost], 0, sizeof(g_line[0]));
    g_line[line_text("went out")].st = L_SENT;
    g_line[line_text("was removed")].st = L_REMOVED;
    outbox_reset();
    outbox_set_ops(&OPS);
    outbox_load();
    check(outbox_lines() && !outbox_lines() && line_text("lost its line") == g_lines - 1 && outbox_count(3) == 2,
          "restart: a missing line is added, once; what is done or removed goes");
    g_offline = false;
    turns(3);
    check(g_peer_n == 2 && peer_count(3, "has a line") == 1 && peer_count(3, "lost its line") == 1 && outbox_count(3) == 0,
          "restart: only the two that wait are sent");

    /* 13. removed from the chat while it waits */
    reset_counts();
    g_offline = true;
    type(3, 730, "stays");
    type(3, 731, "goes");
    int l = line_text("goes");
    g_line[l].st = L_REMOVED;
    check(outbox_has(3, g_line[l].id), "a waiting message is found by its id");
    outbox_remove(3, g_line[l].id);
    check(!outbox_has(3, g_line[l].id) && outbox_count(3) == 1, "removed from the chat: it does not wait any more");
    g_offline = false;
    turns(3);
    check(g_peer_n == 1 && peer_count(3, "stays") == 1, "and is not sent");

    /* 14. a long text beside 64 KB that wait: sent at once, refused if it
     * would have to wait */
    reset_counts();
    char *big = malloc(SG_TEXT_MAX + 1);
    memset(big, 'b', SG_TEXT_MAX);
    big[SG_TEXT_MAX] = '\0';
    g_offline = true;
    for (int k = 0; k < 5; k++) type(3, 740 + (uint32_t)k, big);
    uint32_t waits = outbox_bytes();
    check(outbox_count(3) == (int)(waits / SG_TEXT_MAX) && waits + SG_TEXT_MAX > OUTBOX_BYTES_MAX, "the waiting text is at its limit");
    reset_counts();
    type(7, 750, big);
    check(g_full_ev == 1 && outbox_count(7) == 0, "offline: one more long text is refused");
    reset_counts();
    g_offline = false;
    type(7, 751, big);
    check(g_sent_ev == 1 && g_full_ev == 0 && outbox_bytes() == waits, "the relay is there: it goes out at once");
    reset_counts();
    g_link_up = false;
    type(7, 752, big);
    check(g_full_ev == 1 && g_pending_ev == 0 && outbox_count(7) == 0 && outbox_bytes() == waits, "the relay is not there: refused, visibly");
    g_link_up = true;
    outbox_connected();
    turns(10);
    free(big);

    check(kv_count() == 0 && lines_waiting() == 0, "nothing left in the store once all went out");

    printf("%s (%d failed)\n", g_fail ? "FAIL" : "PASS", g_fail);
    return g_fail ? 1 : 0;
}
