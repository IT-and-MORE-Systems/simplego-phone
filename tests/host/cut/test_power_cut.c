/**
 * SimpleGo - test_power_cut.c
 * Phone 38: the power goes at every write, or the card reports an error
 * there. What a contact sent and what the user wrote must survive it.
 *
 * Each case runs once without a cut. Then it runs again for every write it
 * makes (a sector of the card, a sealed record, a message to the relay):
 * the power goes after the write and in the middle of it, or the write
 * fails. The device starts again, the relay delivers what was not
 * acknowledged, two more messages arrive and the user writes one. Then the
 * chat, the outbox, the ratchet, the Vault and the file system are looked
 * at. The numbers count runs that break a rule:
 *
 *   1  a message the relay got an ACK for is not in the chat, twice or in
 *      the wrong place
 *   2  a second tick went out for a message that is not stored
 *   3  the chat does not open, takes no messages, or another message
 *      changed
 *   4  the next message does not decrypt, in one direction or the other
 *   5  an own message went out and is not in the chat, or "waiting" stands
 *      for a message that is not in the outbox
 *   6  a note or a file is lost, or two names share clusters
 *   7  something was dropped in silence
 *   8  a deleted text is still in a file or a record
 *   S  the stored ratchet is not the one the device works with
 *
 * test_power_cut [-v] [-report] [-more] [-gN] [case...]
 *   -gN      which kinds: 1 one cut, 2 an error and the device goes on, 4 an
 *            error and a restart, 8 two cuts, 16 a sealed record that does
 *            not read at one start, 32 one that NVS dropped (sum; the first
 *            five without it)
 *   case     the short names in CASES, or "situations", or "older" (a change
 *            of a message is cut, an older firmware starts and appends a
 *            message, then this one starts again; "older3": one of them)
 *   -report  only the table, no failure (for the numbers of older code)
 *   -more    more lengths of the chat, more cuts during the start after a cut
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#define CUT_HARNESS
#include "cut_port.h"
#include "cut_world.h"
#include <stdarg.h>
#include "simplego_core.h"
#include "smp_chat_local.h"
#include "sg_files.h"
#include "sg_vault.h"
#include "sg_app_store.h"
#include "sg_cardfile.h"
#include "sg_xftp.h"
#include "sg_crypto.h"
#include "smp_storage.h"
#include "sg_card.h"

#define SECRET "SECRETTEXT"

typedef enum {
    RX = 1,             /* the relay repeats it: in the end it must have happened */
    OWN,                /* the user wrote it: before or after */
    ALL_OR_NONE,        /* the old lines are all there or all gone */
} rule_t;

typedef struct {
    const char *key, *name;
    void (*prep)(int m);
    void (*op)(void);
    rule_t rule;
    void (*settle)(void);
    int (*vault)(char *why, size_t cap, bool last);     /* the Vault's own checks; last: everything was delivered */
    const char *gone;                           /* must not be found any more */
    int len[6];                                 /* old messages in the chat; 0 ends the list, -1 is none */
} case_t;

/* everything that has to outlive a restart */
typedef struct {
    snap_t base, ref, s0, s1, s2;
    long total;
    uint32_t note, item, item0, folder;
    int m;
    long runs, bad[9];
    bool hit[9];                    /* in this run */
    bool ref_differs;
    bool error;                     /* this run: writes fail, the power stays */
    long all_runs, all_bad[9];
    char why[9][200];
    int shown;
    struct { char k[16]; uint16_t rules; } rec_bad[64];     /* the rules that were broken without this record */
    bool verbose, report, more;
    const case_t *c;
    int others;
} test_t;
static test_t *T;

/* ============================================================
 * Old state of the chat and the card
 * ============================================================ */

static void other_files(int from, int n)
{
    static uint8_t b[20000];
    memset(b, 0x5a, sizeof(b));
    for (int i = from; i < from + n; i++) {
        char p[48];
        snprintf(p, sizeof(p), "/sdcard/simplego/data/o%07d.dat", i);
        cut_file_t *f = cut_fopen(p, "wb");
        if (f) { cut_fwrite(b, 1, sizeof(b), f); cut_fclose(f); }
    }
}

static void old_chat(int m)
{
    other_files(0, 20 + m % 5);
    for (int i = 0; i < m; i++) {
        char id[16], t[64];
        snprintf(id, sizeof(id), "m%d", i);
        snprintf(t, sizeof(t), i == 1 ? SECRET " of message %d" : "message number %d", i);
        peer_text(id, t);
        relay_pump();
        W->qn = W->qh = 0;
        if (i == 0) other_files(100, 14);
        if (i % 4 == 2) {
            snprintf(t, sizeof(t), "own number %d", i);
            user_text(t);
            app_settle();
            peer_read();
        }
    }
    /* a free place in the directory, or two, in another sector than the
     * chat's: a name that moves is written there and then taken away here */
    cut_remove("/sdcard/simplego/data/o0000007.dat");
    if (m % 2 == 0) cut_remove("/sdcard/simplego/data/o0000009.dat");
    W->on = 0;
}

/* ============================================================
 * The cases
 * ============================================================ */

static void op_rx(void) { relay_pump(); }

static void p_text(int m) { (void)m; peer_text("new", "a new message"); }

static void p_long(int m)
{
    (void)m;
    static char t[12001];
    for (int i = 0; i < 12000; i++) t[i] = (char)('a' + i % 26);
    peer_text("new", t);
}

/* turns of the conversation: the contact answers, the ratchet and its KEM move */
static void p_turn(int m)
{
    (void)m;
    user_text("a question");
    app_settle();
    peer_read();
    W->on = 0;
    peer_text("new", "the answer");
}

static void p_batch(int m)
{
    (void)m;
    static const char *const ids[] = { "b1", "b2", "b3" };
    char j[900], *p = j;
    *p++ = '[';
    for (int i = 0; i < 3; i++)
        p += sprintf(p, "%s{\"v\":\"1-16\",\"msgId\":\"b%d\",\"event\":\"x.msg.new\",\"params\":{\"content\":{\"type\":\"text\",\"text\":\"part %d\"}}}",
                     i ? "," : "", i + 1, i + 1);
    strcpy(p, "]");
    peer_say(j, 2900, 3, ids);
}

static void change(const char *event, const char *ref, const char *rest)
{
    char j[700];
    snprintf(j, sizeof(j), "{\"v\":\"1-16\",\"msgId\":\"chg\",\"event\":\"%s\",\"params\":{\"msgId\":\"%s\"%s}}", event, ref, rest);
    peer_say(j, 2900, 0, NULL);
}
static void p_edit_long(int m) { (void)m; change("x.msg.update", "m1", ",\"content\":{\"type\":\"text\",\"text\":\"this text is much longer than the one that was there before it was changed, and longer still, so that it needs more room than any spare place its record may have had from the beginning\"}"); }
static void p_edit_short(int m) { (void)m; change("x.msg.update", "m1", ",\"content\":{\"type\":\"text\",\"text\":\"short\"}"); }
static void p_delete(int m) { (void)m; change("x.msg.del", "m1", ""); }
static void p_react(int m) { (void)m; change("x.msg.react", "m1", ",\"reaction\":{\"type\":\"emoji\",\"emoji\":\"\xF0\x9F\x91\x8D\"},\"add\":true"); }

/* a batch that brings a text and changes an old message */
static void p_mixed(int m)
{
    (void)m;
    static const char *const ids[] = { "b1", "b2" };
    peer_say("[{\"v\":\"1-16\",\"msgId\":\"b1\",\"event\":\"x.msg.new\",\"params\":{\"content\":{\"type\":\"text\",\"text\":\"first\"}}},"
             "{\"v\":\"1-16\",\"msgId\":\"c1\",\"event\":\"x.msg.update\",\"params\":{\"msgId\":\"m1\",\"content\":{\"type\":\"text\",\"text\":\"changed\"}}},"
             "{\"v\":\"1-16\",\"msgId\":\"c2\",\"event\":\"x.info\",\"params\":{\"profile\":{\"displayName\":\"New Name\",\"fullName\":\"\"}}},"
             "{\"v\":\"1-16\",\"msgId\":\"b2\",\"event\":\"x.call.inv\",\"params\":{\"callId\":\"Y2FsbA==\",\"invitation\":{\"callType\":{}}}}]", 2900, 2, ids);
}

/* Apps 19: an App's payload that no App here takes: its text stands in the chat, plain */
static void p_app_text(int m)
{
    (void)m;
    const char *id = "new";
    peer_say("{\"v\":\"1-16\",\"msgId\":\"new\",\"event\":\"x.msg.new\",\"params\":{\"content\":{\"type\":\"simplego.app\","
             "\"app\":\"nobody.here\",\"data\":\"AAEC\",\"text\":\"*What* the App has to say\"}}}", 2900, 1, &id);
}
static int v_app_text(char *why, size_t cap, bool last)
{
    static snap_t s;
    snap_take(&s);
    int i = snap_find(&s, "new", 0);
    if (i < 0 && !last) return 0;
    if (i >= 0 && s.l[i].flags == HISTORY_FLAG_PLAIN) return 0;
    snprintf(why, cap, i < 0 ? "the payload's text is not in the chat" : "the payload's text is not marked plain");
    return 1;
}

static void p_timed(int m)
{
    (void)m;
    const char *id = "new";
    peer_say("{\"v\":\"1-16\",\"msgId\":\"new\",\"event\":\"x.msg.new\",\"params\":{\"content\":{\"type\":\"text\",\"text\":\"TIMEDTEXT that goes\"},\"ttl\":60}}", 2900, 1, &id);
}
static void op_timed(void)
{
    relay_pump();
    user_reads();
    HE->now += 120;
    app_turn();
}
static void s_timed(void)
{
    user_reads();
    HE->now += 3600;
    app_turn();
}

static void p_none(int m) { (void)m; }
static void op_clear(void)
{
    smp_request_clear_history(SLOT);
    app_turn();
}

static void op_direct(void)
{
    user_text("an own message");
    app_turn();
}
static void op_wait(void)
{
    W->offline = true;
    user_text("an own message");
    app_turn();
    W->offline = false;
    app_settle();
}
static void p_waiting(int m)
{
    (void)m;
    W->offline = true;
    user_text("waits already");
    user_text("waits too");
    W->offline = false;
}
static void op_flush(void) { app_settle(); }

static void p_receipt(int m)
{
    (void)m;
    user_text("an own message");
    app_settle();
    peer_read();
    W->on = 0;
    uint8_t v[1 + 1 + 8 + 1 + 32] = { 'V', 1, 0, 0, 0, 0, 0, 0, 0, 9, 32 };
    peer_raw(v, sizeof(v));
}

/* ---- notes ---- */

#define NOTE_OLD "the old text of the note, " SECRET
#define NOTE_NEW "the new text of the note, which is longer than the old one was"

static void p_note(int m)
{
    (void)m;
    uint32_t id = 0;
    sg_vault_write(&id, "Other note", "stays as it is");
    T->item0 = id;
    id = 0;
    sg_vault_write(&id, "Title", NOTE_OLD);
    T->note = id;
}
static void p_note_new(int m) { (void)m; uint32_t id = 0; sg_vault_write(&id, "Other note", "stays as it is"); T->item0 = id; T->note = 0; }
static void op_note_new(void) { uint32_t id = 0; sg_vault_write(&id, "New note", NOTE_NEW); }
static void op_note_change(void) { uint32_t id = T->note; sg_vault_write(&id, "Another title", NOTE_NEW); }
static void op_note_delete(void) { sg_vault_delete(T->note); }

/* ---- an App's records (Apps 19) ---- */

#define AP "lab.app"
#define A_LONG 9000
static void rec_bytes(uint8_t *b, uint8_t v) { for (int i = 0; i < A_LONG; i++) b[i] = (uint8_t)(v * 31 + i * 7 + i / 251); }
static void rec_save(const char *name, uint8_t v, size_t n, sg_app_store_kind_t k)
{
    static uint8_t b[A_LONG];
    rec_bytes(b, v);
    sg_app_store_save(AP, name, b, n, k);
}
/* 0: none, 1 or 2: this version, -1: not now, -2: something else */
static int rec_is(const char *name, size_t n1, size_t n2)
{
    static uint8_t b[A_LONG + 1], w[A_LONG];
    size_t n = 0;
    int rc = sg_app_store_load(AP, name, b, sizeof(b), &n);
    if (rc == SG_APP_STORE_NONE) return 0;
    if (rc != SG_APP_STORE_OK) return -1;
    for (int v = 1; v <= 2; v++) {
        rec_bytes(w, (uint8_t)v);
        if (n == (v == 1 ? n1 : n2) && memcmp(b, w, n) == 0) return v;
    }
    return -2;
}
static void p_rec_none(int m) { (void)m; rec_save("other", 1, 700, SG_APP_STORE_LARGE); }
static void p_rec(int m) { p_rec_none(m); rec_save("it", 1, 5000, SG_APP_STORE_LARGE); }
static void p_rec_small(int m) { p_rec_none(m); rec_save("it", 1, 1143, SG_APP_STORE_SMALL); }
static void op_rec(void) { rec_save("it", 2, A_LONG, SG_APP_STORE_LARGE); }
static void op_rec_small(void) { rec_save("it", 2, 300, SG_APP_STORE_SMALL); }
static void op_rec_wipe(void) { sg_app_store_wipe(AP); }
static int rec_check(char *why, size_t cap, size_t n1, size_t n2, bool none)
{
    int it = rec_is("it", n1, n2), other = rec_is("other", 700, 700);
    if (it == -2 || it < 0 || (it == 0 && !none)) snprintf(why, cap, "the App's record %s", it == 0 ? "was never there" : it == -1 ? "does not read" : "is neither the old nor the new one");
    else if (other != 1) snprintf(why, cap, "another record of the App is gone (%d)", other);
    else return 0;
    return 1;
}
/* what does not count any more is not readable, either */
static int rec_old(char *why, size_t cap)
{
    extern int sg_app_store_own_files(char (*out)[13], int cap);
    char n[8][13], path[64];
    int k = sg_app_store_own_files(n, 8), whole = 0;
    for (int i = 0; i < k; i++) {
        uint8_t *b = NULL;
        size_t l = 0;
        snprintf(path, sizeof(path), "/sdcard/simplego/data/%s", n[i]);
        if (sg_cardfile_get(path, 20000, &b, &l) == 1) whole += memcmp(b, SG_CARDFILE_GONE, SG_CARDFILE_GONE_LEN) != 0;
        cut_free(b);
    }
    if (whole <= k / 2) return 0;
    snprintf(why, cap, "%d files for %d records can be read", whole, k / 2);
    return 1;
}
static int v_rec_new(char *w, size_t c, bool last) { return rec_check(w, c, 0, A_LONG, true) || (last && rec_old(w, c)); }
static int v_rec(char *w, size_t c, bool last) { return rec_check(w, c, 5000, A_LONG, false) || (last && rec_old(w, c)); }
static int v_rec_small(char *w, size_t c, bool last) { (void)last; return rec_check(w, c, 1143, 300, false); }
static int v_rec_wipe(char *why, size_t cap, bool last)
{
    /* cut off, it is done again until it says that it is done */
    if (last && sg_app_store_wipe(AP) != SG_APP_STORE_OK) { snprintf(why, cap, "the wipe does not end"); return 1; }
    int it = rec_is("it", 5000, 0), other = rec_is("other", 700, 700);
    if (it == -2 || other == -2 || (last && (it || other))) { snprintf(why, cap, "after the wipe: %d, %d", it, other); return 1; }
    return last && rec_old(why, cap);
}

/* the notes and the Vault's list agree, each opens, with its old or its new text */
static int notes_check(char *why, size_t cap, bool must, bool may_go)
{
    sg_note_info_t *l = cut_calloc(SG_VAULT_MAX_NOTES, sizeof(*l));
    sg_files_node_t *f = cut_calloc(64, sizeof(*f));
    char *tx = cut_calloc(1, SG_NOTE_TEXT_MAX);
    int n = sg_vault_list(l, SG_VAULT_MAX_NOTES), k = sg_files_list(SG_AREA_NOTES, 0, f, 64), rc = 0;
    bool other = false, it = false;
    for (int i = 0; i < k && !rc; i++) {
        char ti[SG_NOTE_TITLE_MAX];
        if (sg_vault_read(f[i].note, ti, sizeof(ti), tx, SG_NOTE_TEXT_MAX, NULL) != 0) {
            snprintf(why, cap, "the note \"%s\" is listed and does not open", f[i].name);
            rc = 1;
        } else if (strcmp(ti, f[i].name) != 0) {
            snprintf(why, cap, "the note \"%s\" is listed as \"%s\"", ti, f[i].name);
            rc = 1;
        } else if (strcmp(ti, "Other note") == 0) {
            other = strcmp(tx, "stays as it is") == 0;
        } else if (strcmp(tx, NOTE_OLD) == 0 || strcmp(tx, NOTE_NEW) == 0) {
            it = true;
        } else {
            snprintf(why, cap, "the note has another text");
            rc = 1;
        }
    }
    if (!rc && n != k) { snprintf(why, cap, "%d note(s) stored, %d in the Vault", n, k); rc = 1; }
    if (!rc && !other) { snprintf(why, cap, "another note is gone"); rc = 1; }
    if (!rc && must && !may_go && !it) { snprintf(why, cap, "the note is gone"); rc = 1; }
    cut_free(l); cut_free(f); cut_free(tx);
    return rc;
}
/* the user still sees it */
static bool note_listed(uint32_t id)
{
    static sg_files_node_t f[64];
    int k = sg_files_list(SG_AREA_NOTES, 0, f, 64);
    for (int i = 0; i < k; i++) if (f[i].note == id) return true;
    return false;
}
static int v_note(char *w, size_t c, bool last) { (void)last; return notes_check(w, c, true, false); }
static int v_note_new(char *w, size_t c, bool last) { (void)last; return notes_check(w, c, false, true); }
static int v_note_del(char *w, size_t c, bool last) { (void)last; return notes_check(w, c, true, true); }

/* ---- files ---- */

/* the same as an app sends it: the description behind the message, in two
 * parts (Phone 38: a lock or a cut comes in between) */
static void file_msg_parts(const char *id, const char *name)
{
    static char d[2000], j[3000], one[1000];
    descr_json(d);
    snprintf(j, sizeof(j), "{\"v\":\"1-16\",\"msgId\":\"%s\",\"event\":\"x.msg.new\",\"params\":{\"content\":{\"type\":\"file\",\"text\":\"\"},"
             "\"file\":{\"fileName\":\"%s\",\"fileSize\":9000,\"fileDescr\":{\"fileDescrText\":\"\",\"fileDescrPartNo\":0,\"fileDescrComplete\":false}}}}",
             id, name);
    peer_say(j, 6000, 1, &id);
    size_t half = strlen(d) / 2;
    while (d[half - 1] == '\\') half--;          /* not inside an escaped line end */
    memcpy(one, d, half);
    one[half] = '\0';
    for (int no = 1; no < 3; no++) {
        snprintf(j, sizeof(j), "{\"v\":\"1-16\",\"event\":\"x.msg.file.descr\",\"params\":{\"msgId\":\"%s\",\"fileDescr\":"
                 "{\"fileDescrText\":\"%s\",\"fileDescrPartNo\":%d,\"fileDescrComplete\":%s}}}", id, no == 1 ? one : d + half, no,
                 no == 2 ? "true" : "false");
        peer_say(j, 6000, 0, NULL);
    }
}
static void with_file(const char *id, const char *name, uint8_t v)
{
    file_msg(id, name);
    relay_pump();
    W->qn = W->qh = 0;
    W->on = 0;
    if (download(id, v) != 0) { printf("the file did not load\n"); exit(3); }
}
static uint32_t item_named(const char *name)
{
    static sg_files_node_t f[64];
    int n = sg_files_recent(f, 64);
    for (int i = 0; i < n; i++) if (strcmp(f[i].name, name) == 0) return f[i].id;
    return 0;
}
static void p_offer(int m) { (void)m; with_file("f0", "witness.txt", 1); file_msg("f1", "second.txt"); }
static void p_offer_parts(int m) { (void)m; with_file("f0", "witness.txt", 1); file_msg_parts("f1", "second.txt"); }
static void p_file(int m)
{
    p_offer(m);
    relay_pump();
    W->qn = W->qh = 0;
    W->on = 0;
}
static void op_file_in(void) { download("f1", 2); }
static void p_file_there(int m)
{
    (void)m;
    with_file("f0", "witness.txt", 1);
    with_file("f1", "second.txt", 2);
    T->item = item_named("second.txt");
    sg_files_node_t n;
    if (!T->item || sg_files_get(T->item, &n) != SG_FILES_OK) { printf("no item\n"); exit(3); }
    if (sg_files_folder_new((sg_area_t)n.area, 0, "Folder", &T->folder) != SG_FILES_OK) { printf("no folder\n"); exit(3); }
}
static void op_file_move(void) { sg_files_move(T->item, T->folder); }
static void op_file_name(void)
{
    sg_files_rename(T->item, "a much longer name than the one it had before, longer than the index keeps in its own record.txt");
}
static void op_file_del(void)
{
    sg_files_delete(T->item);
    sg_files_chat_remove(SLOT, "f1");
}

static bool item_reads(uint32_t id, uint8_t v)
{
    uint8_t *b = NULL;
    size_t n = 0;
    static uint8_t w[9000];
    file_bytes(w, v);
    bool ok = sg_files_load(id, 20000, &b, &n) == SG_FILES_OK && n == 9000 && memcmp(b, w, 9000) == 0;
    sg_files_free(b, n);
    return ok;
}
static int files_check(char *why, size_t cap, bool second, bool offered)
{
    uint32_t w = item_named("witness.txt");
    if (!w || !item_reads(w, 1)) { snprintf(why, cap, "another file of the Vault is %s", w ? "damaged" : "gone"); return 1; }
    sg_files_chat_t c;
    int g = sg_files_chat_get(SLOT, "f1", &c);
    uint32_t s = 0;
    static sg_files_node_t f[64];
    int n = sg_files_recent(f, 64);
    for (int i = 0; i < n; i++) if (f[i].id != w && strcmp(f[i].name, "third.txt") != 0) s = f[i].id;
    if (s && !item_reads(s, 2)) { snprintf(why, cap, "the file is listed and does not open"); return 1; }
    if (second && !s) { snprintf(why, cap, "the file is gone from the Vault"); return 1; }
    if (offered && g != SG_FILES_OK) { snprintf(why, cap, "the file cannot be loaded any more"); return 1; }
    if (g == SG_FILES_OK && c.state == SG_FILES_CHAT_PENDING) {
        char *d = NULL; size_t dl = 0;
        if (sg_files_chat_pending_data(SLOT, "f1", &d, &dl, NULL, NULL) != SG_FILES_OK) { snprintf(why, cap, "the file's description is gone"); return 1; }
        cut_free(d);
        if (offered && download("f1", 2) != 0) { snprintf(why, cap, "the file does not load after the cut"); return 1; }
    }
    return 0;
}
static int v_file(char *w, size_t c, bool last) { (void)last; return files_check(w, c, false, true); }
static int v_offer(char *w, size_t c, bool last) { return files_check(w, c, false, last); }
static int v_file_there(char *w, size_t c, bool last) { (void)last; return files_check(w, c, true, true); }
static int v_file_del(char *w, size_t c, bool last) { (void)last; return files_check(w, c, false, false); }

static const case_t CASES[] = {
    { "first",   "first message of a chat",        p_text,       op_rx,          RX,  NULL, NULL, NULL, { -1 } },
    { "text",    "a received message",             p_text,       op_rx,          RX,  NULL, NULL, NULL, { 2, 9, 16, 23 } },
    { "turn",    "an answer (the KEM moves)",      p_turn,       op_rx,          RX,  NULL, NULL, NULL, { 2, 11 } },
    { "long",    "a long received message",        p_long,       op_rx,          RX,  NULL, NULL, NULL, { 2, 7 } },
    { "batch",   "a batch of three",               p_batch,      op_rx,          RX,  NULL, NULL, NULL, { 2, 12 } },
    { "mixed",   "a batch: text, edit, name, call", p_mixed,     op_rx,          RX,  NULL, NULL, NULL, { 3, 12 } },
    { "editl",   "an edit, longer",                p_edit_long,  op_rx,          RX,  NULL, NULL, SECRET, { 3, 9 } },
    { "edits",   "an edit, shorter",               p_edit_short, op_rx,          RX,  NULL, NULL, SECRET, { 3, 9 } },
    { "delete",  "a deletion",                     p_delete,     op_rx,          RX,  NULL, NULL, SECRET, { 3, 9 } },
    { "react",   "a reaction",                     p_react,      op_rx,          RX,  NULL, NULL, NULL, { 3, 9 } },
    { "apptext", "the text of an App's payload",   p_app_text,   op_rx,          RX,  NULL, v_app_text, NULL, { 2, 9 } },
    { "timed",   "a disappearing message",         p_timed,      op_timed,       RX,  s_timed, NULL, "TIMEDTEXT", { 2, 9 } },
    { "clear",   "clearing the chat",              p_none,       op_clear,       ALL_OR_NONE, NULL, NULL, SECRET, { 3, 9 } },
    { "direct",  "an own message, sent at once",   p_none,       op_direct,      OWN, NULL, NULL, NULL, { -1, 2, 9 } },
    { "wait",    "an own message that waits",      p_none,       op_wait,        OWN, NULL, NULL, NULL, { 2, 9 } },
    { "status",  "two waiting messages go out",    p_waiting,    op_flush,       RX,  NULL, NULL, NULL, { 2, 9 } },
    { "receipt", "the second tick arrives",        p_receipt,    op_rx,          RX,  NULL, NULL, NULL, { 2, 9 } },
    { "noten",   "a new note",                     p_note_new,   op_note_new,    OWN, NULL, v_note_new, NULL, { 1 } },
    { "notec",   "a note changed",                 p_note,       op_note_change, OWN, NULL, v_note, SECRET, { 1 } },
    { "noted",   "a note deleted",                 p_note,       op_note_delete, OWN, NULL, v_note_del, SECRET, { 1 } },
    { "recnew",  "an App's first record",          p_rec_none,   op_rec,         OWN, NULL, v_rec_new, NULL, { 1 } },
    { "rec",     "an App's record replaced",       p_rec,        op_rec,         OWN, NULL, v_rec, NULL, { 1 } },
    { "recsml",  "an App's keys replaced",         p_rec_small,  op_rec_small,   OWN, NULL, v_rec_small, NULL, { 1 } },
    { "recwipe", "an App is removed",              p_rec,        op_rec_wipe,    OWN, NULL, v_rec_wipe, NULL, { 1 } },
    { "offer",   "a file is offered",              p_offer,      op_rx,          RX,  NULL, v_offer, NULL, { 1 } },
    { "parts",   "its description in two parts",   p_offer_parts, op_rx,         RX,  NULL, v_offer, NULL, { 1 } },
    { "filein",  "a file into the Vault",          p_file,       op_file_in,     OWN, NULL, v_file, NULL, { 1 } },
    { "filemv",  "a file moved",                   p_file_there, op_file_move,   OWN, NULL, v_file_there, NULL, { 1 } },
    { "filenm",  "a file renamed",                 p_file_there, op_file_name,   OWN, NULL, v_file_there, NULL, { 1 } },
    { "filedel", "a file deleted",                 p_file_there, op_file_del,    OWN, NULL, v_file_del, NULL, { 1 } },
};
#define NCASES ((int)(sizeof(CASES) / sizeof(CASES[0])))

/* ============================================================
 * What is looked at
 * ============================================================ */

static void bad(int rule, const char *fmt, ...)
{
    char t[200];
    va_list a;
    va_start(a, fmt);
    vsnprintf(t, sizeof(t), fmt, a);
    va_end(a);
    T->hit[rule] = true;
    if (!T->why[rule][0]) snprintf(T->why[rule], sizeof(T->why[rule]), "%s", t);
    if (T->verbose) printf("      rule %d: %s\n", rule, t);
}

/* a received line by its id, an own one by its text (its id is random) */
static bool same_line(const line_t *a, const line_t *b)
{
    if (a->dir != b->dir) return false;
    return a->dir ? strcmp(a->id, b->id) == 0 : a->hash == b->hash;
}
static int find_line(const snap_t *s, const line_t *l, int from)
{
    for (int i = from; i < s->n; i++) if (same_line(&s->l[i], l)) return i;
    return -1;
}
static bool same_form(const line_t *a, const line_t *b)
{
    return a->hash == b->hash && a->flags == b->flags && strcmp(a->re, b->re) == 0 && strcmp(a->own, b->own) == 0 && a->ttl == b->ttl;
}

static bool went_out(const char *id)
{
    char tag[48];
    snprintf(tag, sizeof(tag), "text %s", id);
    for (int i = 0; i < W->on; i++) if (strcmp(W->o[i].tag, tag) == 0) return true;
    return false;
}

/* right after the restart, before the relay delivers anything again */
static void look_first(const snap_t *s)
{
    if (!s->open) { bad(3, "the chat does not open"); return; }
    for (int i = 0; i < W->qn; i++) {
        const rmsg_t *m = &W->q[i];
        bool tick = false;
        char tag[40];
        snprintf(tag, sizeof(tag), "receipt %llu", (unsigned long long)m->snd_id);
        for (int k = 0; k < W->on; k++) tick |= strcmp(W->o[k].tag, tag) == 0;
        for (int k = 0; k < m->nids; k++) {
            bool timed = T->c->settle == s_timed;       /* it may be gone already, as it should */
            if (snap_find(s, m->ids[k], 0) >= 0 || timed) continue;
            if (m->acked) bad(1, "acknowledged, but \"%s\" is not in the chat", m->ids[k]);
            if (tick) bad(2, "the second tick went out for \"%s\", which is not stored", m->ids[k]);
        }
    }
    int waiting = 0;
    for (int i = 0; i < s->n; i++) {
        if (s->l[i].dir == HISTORY_DIR_SENT && s->l[i].st == HISTORY_STATUS_PENDING) waiting++;
    }
    if (waiting != outbox_waiting()) bad(5, "%d message(s) \"waiting\" in the chat, %d in the outbox", waiting, outbox_waiting());
    for (int i = 0; i < W->on; i++) {
        if (strncmp(W->o[i].tag, "text ", 5) == 0 && snap_find(s, W->o[i].tag + 5, 0) < 0)
            bad(5, "an own message went out and is not in the chat");
    }
}

/* after everything was delivered: s against the run without a cut */
static void look_last(const snap_t *s)
{
    const snap_t *r = &T->ref, *b = &T->base;
    if (!s->open) { bad(3, "the chat does not open"); return; }
    if (!relay_empty()) bad(3, "the chat takes no message any more: the relay keeps it");
    int at = -1, missing_old = 0, old = 0;
    for (int i = 0; i < r->n; i++) {
        const line_t *l = &r->l[i];
        int k = find_line(s, l, 0), was = find_line(b, l, 0);
        if (was >= 0) old++;
        if (k < 0) {
            if (i < 3 && s->n >= SNAP_MAX - 2) continue;        /* scrolled out */
            if (was >= 0) { missing_old++; if (T->c->rule != ALL_OR_NONE) bad(3, "the old message \"%s\" is gone", l->head); }
            else if (strcmp(l->id, "later1") == 0 || strcmp(l->id, "later2") == 0 || strcmp(l->head, "own later") == 0)
                bad(3, "a later message cannot be read");
            else if (l->dir) bad(1, "the message \"%s\" is not in the chat", l->id);
            else if (T->c->rule == RX) bad(5, "the own message \"%s\" is not in the chat", l->head);
            else if (went_out(l->id)) bad(5, "an own message went out and is not in the chat");
            continue;
        }
        if (find_line(s, l, k + 1) >= 0) bad(1, "\"%s\" is in the chat twice", l->head);
        if (k < at) bad(1, "\"%s\" is in the wrong place", l->head);
        at = k;
        const line_t *g = &s->l[k];
        if (!same_form(g, l)) {
            if (was >= 0 && same_form(g, &b->l[was])) {
                if (T->c->rule == RX) bad(7, "a change of \"%s\" was dropped", l->head);
            } else {
                bad(3, "\"%s\" has another form: \"%s\"", l->head, g->head);
            }
        }
        if (l->dir == HISTORY_DIR_SENT && g->st == HISTORY_STATUS_PENDING) bad(5, "\"%s\" waits for ever", l->head);
        /* after a write error "not sent" may be true, after a cut it is not */
        if (l->dir == HISTORY_DIR_SENT && g->st == HISTORY_STATUS_FAILED && l->st != HISTORY_STATUS_FAILED &&
            (!T->error || went_out(g->id)))
            bad(5, "\"%s\" is marked as not sent", l->head);
        if (l->dir && l->ts != g->ts) bad(1, "\"%s\" has another time", l->head);
    }
    for (int i = 0; i < s->n; i++) {
        const line_t *l = &s->l[i];
        if (find_line(r, l, 0) >= 0 || find_line(b, l, 0) >= 0) continue;
        bad(3, "a line nobody wrote: \"%s\"", l->head);
    }
    if (T->c->rule == ALL_OR_NONE) {
        int n = 0;
        for (int i = 0; i < b->n; i++) n += find_line(s, &b->l[i], 0) >= 0;
        if (n && n < b->n - 3) bad(3, "%d of %d old messages are left", n, b->n);
        (void)missing_old; (void)old;
    }
}

static void look_card(void)
{
    static fsck_t f;
    env_fsck(&f);
    if (f.shared || f.freed || f.shorter) bad(6, "%s", f.what);
}

static bool text_may_be_there(void)
{
    /* the old text is still the message's, or the note was not deleted */
    for (int i = 0; i < T->s1.n; i++) {
        if (strstr(T->s1.l[i].head, T->c->gone)) return true;
        /* a chat that was not cleared: the line may stand above the ones loaded */
        if (T->c->rule == ALL_OR_NONE && find_line(&T->base, &T->s1.l[i], 0) >= 0) return true;
    }
    if (!T->c->vault || !note_listed(T->note)) return false;
    static char tx[SG_NOTE_TEXT_MAX];
    return sg_vault_read(T->note, NULL, 0, tx, sizeof(tx), NULL) == 0 && strstr(tx, T->c->gone);
}

/* ============================================================
 * One run
 * ============================================================ */

static void afterwards(snap_t *out)
{
    relay_pump();
    app_settle();
    peer_read();
    peer_text("later1", "a later message");
    peer_text("later2", "and one more");
    for (int i = 0; i < W->qn; i++) W->q[i].tries = 0;
    relay_pump();
    user_text("own later");
    app_settle();
    if (T->c->settle) T->c->settle();
    peer_read();
    snap_take(out);
}

static void run_one(cut_mode_t mode, long at, bool go_on, long at2)
{
    memset(T->hit, 0, sizeof(T->hit));
    world_rollback();
    HE->refused = 0;
    const bool rd = mode >= CUT_RD_ERR;
    const char *key = rd ? HE->kv0[at].k : "";
    if (rd && mode == CUT_RD_GONE) env_damage(key);
    if (rd && mode != CUT_RD_GONE && !go_on) env_unread(mode == CUT_RD_MEM ? RD_NOMEM : RD_ALWAYS, key, false);
    world_boot();
    if (rd && mode != CUT_RD_GONE && go_on) env_unread(mode == CUT_RD_MEM ? RD_NOMEM : RD_ALWAYS, key, false);
    char why[160];
    HE->steps = 0;
    HE->mode = rd ? CUT_NONE : mode;
    HE->at = at;
    HE->armed = !rd;
    if (__builtin_setjmp(HE->jb) == 0) T->c->op();
    HE->armed = false;
    HE->mode = CUT_NONE;
    env_unread(RD_GOOD, NULL, false);
    W->offline = false;
    T->error = mode != CUT_WHOLE && mode != CUT_HALF;
    if (go_on && mode == CUT_ERR_SAME) {
        /* the card goes on refusing that write while the relay is asked again
         * and again: nothing may be given up */
        for (int r = 0; r < 8; r++) {
            for (int i = 0; i < W->qn; i++) W->q[i].tries = 0;
            relay_pump();
            app_settle();
            HE->now += 70;
        }
    }
    HE->refused = 0;
    if (go_on) {
        /* the card works again: the relay is asked once more in the same run */
        for (int i = 0; i < W->qn; i++) W->q[i].tries = 0;
        relay_pump();
        app_settle();
        if (!ratchet_same_as_stored(why, sizeof(why))) bad(0, "stored and used ratchet differ: %s", why);
    }
    if (at2 >= 0) {
        /* the power goes once more while the device starts and catches up */
        HE->steps = 0;
        HE->mode = at2 & 1 ? CUT_HALF : CUT_WHOLE;
        HE->at = at2 / 2;
        HE->armed = true;
        if (__builtin_setjmp(HE->jb) == 0) { world_boot(); relay_pump(); app_settle(); }
        HE->armed = false;
        HE->mode = CUT_NONE;
    }
    if (T->verbose && rd) printf("   -- \"%s\" %s%s\n", key, mode == CUT_RD_GONE ? "dropped" : "does not read", go_on ? " (after the start)" : "");
    else if (T->verbose) printf("   -- %s%s at write %ld%s\n", mode == CUT_WHOLE ? "cut after" : mode == CUT_HALF ? "cut in" : "error", go_on ? " (goes on)" : "", at, at2 >= 0 ? ", then once more" : "");
    world_boot();
    snap_take(&T->s0);
    if (T->verbose) snap_print("after the start", &T->s0);
    look_first(&T->s0);
    if (!ratchet_same_as_stored(why, sizeof(why))) bad(0, "stored and used ratchet differ: %s", why);
    if (T->c->vault && T->c->vault(why, sizeof(why), false) != 0) bad(6, "%s", why);
    look_card();
    W->peer_bad = false;
    afterwards(&T->s1);
    if (T->verbose) snap_print("afterwards", &T->s1);
    look_last(&T->s1);
    if (W->peer_bad) bad(4, "a message of the device does not decrypt at the contact");
    for (int i = 0; i < W->qn; i++) {
        /* a message that arrived and is in no form in the chat: it did not decrypt */
        if (strncmp(W->q[i].nids ? W->q[i].ids[0] : "", "later", 5) == 0 && snap_find(&T->s1, W->q[i].ids[0], 0) < 0)
            bad(4, "the next message does not arrive: \"%s\"", W->q[i].ids[0]);
    }
    if (!ratchet_same_as_stored(why, sizeof(why))) bad(0, "stored and used ratchet differ: %s", why);
    world_boot();
    snap_take(&T->s2);
    if (T->s2.n != T->s1.n || T->s2.open != T->s1.open) bad(3, "after a restart the chat has %d lines, before %d", T->s2.n, T->s1.n);
    look_card();
    if (T->c->vault && T->c->vault(why, sizeof(why), true) != 0) bad(6, "%s", why);
    if (T->c->gone && !text_may_be_there()) {
        char names[120];
        if (env_scan(T->c->gone, names, sizeof(names)) > 0) bad(8, "the text is still in %s", names);
        if (env_scan_records(T->c->gone) > 0) bad(8, "the text is still in a record");
    }
    T->runs++;
    for (int i = 0; i < 9; i++) T->bad[i] += T->hit[i];
    for (int i = 0; i < 9 && rd; i++) {
        if (!T->hit[i]) continue;
        int k = 0;
        while (k < 63 && T->rec_bad[k].k[0] && strcmp(T->rec_bad[k].k, key) != 0) k++;
        snprintf(T->rec_bad[k].k, sizeof(T->rec_bad[k].k), "%s", key);
        T->rec_bad[k].rules |= (uint16_t)(1u << i);
    }
}

static long reference(void)
{
    world_rollback();
    world_boot();
    snap_take(&T->base);
    HE->steps = 0;
    HE->n_sector = HE->n_record = HE->n_net = 0;
    T->c->op();
    long n = HE->steps;
    if (T->verbose) printf("  %s, %d old messages: %ld writes (%ld sectors, %ld records, %ld to the relay)\n", T->c->name, T->m, n, HE->n_sector, HE->n_record, HE->n_net);
    long s = HE->n_sector, r = HE->n_record;
    app_settle();
    char why[160];
    memset(T->hit, 0, sizeof(T->hit));
    if (!ratchet_same_as_stored(why, sizeof(why))) bad(0, "stored and used ratchet differ: %s", why);
    T->ref_differs = T->hit[0];
    afterwards(&T->ref);
    if (T->verbose) snap_print("without a cut", &T->ref);
    HE->n_sector = s; HE->n_record = r;
    return n;
}

/* ============================================================
 * Situations that are no cut: no card, a full or a damaged history, a
 * message that does not decrypt
 * ============================================================ */

static char s_bin[48];              /* the chat's file (a constant after chat_file) */

static void chat_file(void)
{
    char n[13];
    extern bool sg_profile_file_name(const char *l, char out[13]);
    sg_profile_file_name("chat_05.bin", n);
    snprintf(s_bin, sizeof(s_bin), "/sdcard/simplego/data/%s", n);
}

static void patch(long at, const void *b, size_t n)
{
    cut_file_t *f = cut_fopen(s_bin, "r+b");
    cut_fseek(f, at, SEEK_SET);
    cut_fwrite(b, 1, n, f);
    cut_fclose(f);
}

static void d_no_card(void) { HE->no_card = true; }
static void d_card_gone(void) { HE->card_gone = true; }
static void card_back(void)
{
    /* the device mounts a card when it starts */
    HE->no_card = HE->card_gone = false;
    world_boot();
}
static void d_empty(void) { cut_fclose(cut_fopen(s_bin, "wb")); }
static void d_magic(void) { patch(0, "\0\0\0\0", 4); }
static void d_header(void) { uint8_t z[32] = { 0 }; patch(0, z, 32); }
static void d_format(void) { patch(12, "\x77", 1); }
/* the count of a cut before Phone 38: one more than there are records */
static void d_count(void) { uint8_t c[2]; cut_file_t *f = cut_fopen(s_bin, "rb"); cut_fseek(f, 6, SEEK_SET); cut_fread(c, 1, 2, f); cut_fclose(f); c[0]++; patch(6, c, 2); }
static void d_half(void)
{
    uint8_t h[40] = { 0, 200, 3 };
    long n = env_file_size(strrchr(s_bin, '/') + 1);
    patch(n, h, sizeof(h));
}
/* where record i begins */
static long rec_at(int i)
{
    cut_file_t *f = cut_fopen(s_bin, "rb");
    long p = 32;
    uint8_t b[2];
    while (i--) { cut_fseek(f, p, SEEK_SET); cut_fread(b, 1, 2, f); p += (b[0] << 8) | b[1]; }
    cut_fclose(f);
    return p;
}
static void d_length(void) { patch(rec_at(4), "\xff\xff", 2); }
static void d_content(void) { patch(rec_at(4) + 40, "\xff\xff", 2); }
/* A cut of an older firmware left a count one too high, then the last three
 * messages came: each has a number one higher than its place. */
static void d_shifted(void)
{
    uint8_t h[32], mk[32], key[32], aad[5] = { 3, 0, 0, 0, 0 };
    size_t mkn = 0;
    cut_file_t *f = cut_fopen(s_bin, "rb");
    cut_fread(h, 1, 32, f);
    cut_fclose(f);
    static const char info[] = "simplego-hist-v3-424242424242";
    smp_storage_load_blob("hist_mk", mk, 32, &mkn);
    sg_hkdf_sha256(h + 13, 16, mk, 32, (const uint8_t *)info, strlen(info), key, 32);
    for (int i = h[6] - 3; i < h[6]; i++) {
        long at = rec_at(i), n = rec_at(i + 1) - at;
        uint8_t *b = malloc((size_t)n);
        f = cut_fopen(s_bin, "rb");
        cut_fseek(f, at, SEEK_SET);
        cut_fread(b, 1, (size_t)n, f);
        cut_fclose(f);
        aad[4] = (uint8_t)i;
        if (sg_aes256gcm_decrypt(key, b + 3, 12, aad, 5, b + 15, (size_t)n - 31, b + n - 16, b + 15) != 0) { printf("not opened\n"); exit(3); }
        aad[4] = (uint8_t)(i + 1);
        sg_aes256gcm_encrypt(key, b + 3, 12, aad, 5, b + 15, (size_t)n - 31, b + 15, b + n - 16);
        patch(at, b, (size_t)n);
        free(b);
    }
    d_count();
}
/* the most records the header can count, each unreadable */
static void d_full(void)
{
    uint8_t h[32], r[48];
    cut_file_t *f = cut_fopen(s_bin, "rb");
    cut_fread(h, 1, 32, f);
    cut_fclose(f);
    memset(r, 0x5a, sizeof(r));
    r[0] = 0; r[1] = sizeof(r); r[2] = 3;
    f = cut_fopen(s_bin, "wb");
    h[6] = h[7] = 0xff;
    cut_fwrite(h, 1, 32, f);
    for (int i = 0; i < 65535; i++) cut_fwrite(r, 1, sizeof(r), f);
    cut_fclose(f);
}
/* one of the profile's files by its logical name */
static void path_of(char out[48], const char *logical)
{
    char n[13];
    extern bool sg_profile_file_name(const char *l, char out[13]);
    sg_profile_file_name(logical, n);
    snprintf(out, 48, "/sdcard/simplego/data/%s", n);
}
static void copy_of(const char *from, const char *to)
{
    static uint8_t b[200000];
    cut_file_t *f = cut_fopen(from, "rb");
    size_t n = cut_fread(b, 1, sizeof(b), f);
    cut_fclose(f);
    f = cut_fopen(to, "wb");
    cut_fwrite(b, 1, n, f);
    cut_fclose(f);
}
/* A rename as firmware before Phone 38 did it, and the power goes between
 * its two steps: both names lead to the same clusters */
static void half_rename(const char *from, const char *to)
{
    HE->steps = 0;
    HE->mode = CUT_WHOLE;
    HE->at = 0;
    HE->armed = true;
    if (__builtin_setjmp(HE->jb) == 0) cut_rename(from, to);
    HE->armed = false;
    HE->mode = CUT_NONE;
    env_boot();
    if (env_file_size(strrchr(from, '/') + 1) < 0 || env_file_size(strrchr(to, '/') + 1) < 0) {
        printf("no two names\n");
        exit(3);
    }
}
/* The chat's file renamed to .old (an unreadable header, or a former
 * contact's file), or rewritten: .tmp written, .bin removed, .tmp to .bin */
static void chat_paths(char bin[48], char old[48], char tmp[48])
{
    path_of(bin, "chat_05.bin");
    path_of(old, "chat_05.old");
    path_of(tmp, "chat_05.tmp");
    /* the new entry comes to stand in another sector of the directory */
    other_files(900, 40);
}
static void d_twin_old(void) { char b[48], o[48], t[48]; chat_paths(b, o, t); half_rename(b, o); }
static void d_twin_tmp(void)
{
    char b[48], o[48], t[48];
    chat_paths(b, o, t);
    copy_of(b, t);
    cut_remove(b);
    other_files(950, 40);
    half_rename(t, b);
}

/* the index: .tmp written, .bin to .old (step 1), .tmp to .bin (step 2),
 * .old removed */
static void old_index_save(int step)
{
    char bin[48], old[48], tmp[48];
    path_of(bin, "files.bin");
    path_of(old, "files.old");
    path_of(tmp, "files.tmp");
    cut_remove(old);
    other_files(900, 40);
    copy_of(bin, tmp);
    /* another write of the same: its padding differs */
    cut_file_t *f = cut_fopen(tmp, "r+b");
    cut_fseek(f, -1, SEEK_END);
    cut_fwrite("\x77", 1, 1, f);
    cut_fclose(f);
    other_files(950, 40);
    if (step == 1) { half_rename(bin, old); return; }
    cut_rename(bin, old);
    other_files(990, 40);
    half_rename(tmp, bin);
}

static void d_garbled(void) { rmsg_t *m = &W->q[W->qh]; m->env[m->len - 40] ^= 1; }

typedef struct {
    const char *name;
    void (*damage)(void);
    bool restart;               /* between the damage and the message */
    bool lines;                 /* the old lines must still be there */
    const char *line;           /* a line of the device that has to say it */
    bool lost;                  /* the message itself cannot come */
} sit_t;
static const sit_t SITS[] = {
    { "no card while it arrives",       d_no_card, false, true,  NULL, false },
    { "the card is pulled before it arrives", d_card_gone, false, true, NULL, false },
    { "an empty history file",          d_empty,   true,  false, NULL, false },
    { "a header without its mark",      d_magic,   true,  true,  NULL, false },
    { "a header of zeros",              d_header,  true,  true,  NULL, false },
    { "a header of another format",     d_format,  true,  true,  NULL, false },
    { "the count of an old cut",        d_count,   true,  true,  NULL, false },
    { "half a record at the end",       d_half,    true,  true,  NULL, false },
    { "a broken length in the middle",  d_length,  true,  false, "H",  false },
    { "a broken message in the middle", d_content, true,  false, "X",  false },
    { "messages an old cut hid",        d_shifted, true,  true,  NULL, false },
    { "the file with a second name, .old",  d_twin_old, true, true, NULL, false },
    { "the file with a second name, .tmp",  d_twin_tmp, true, true, NULL, false },
    { "65,535 messages in the chat",    d_full,    true,  false, NULL, false },
    { "a message that does not decrypt", d_garbled, false, true, "U",  true },
};

static int situations(void)
{
    int fails = 0;
    static const case_t none = { "sit", "", p_text, op_rx, RX, NULL, NULL, NULL, { 9 } };
    T->c = &none;
    for (size_t i = 0; i < sizeof(SITS) / sizeof(SITS[0]); i++) {
        const sit_t *s = &SITS[i];
        world_new();
        old_chat(9);
        snap_take(&T->base);
        peer_text("new", "a new message");
        chat_file();
        s->damage();
        if (s->restart) world_boot();
        chat_file();
        char why[160] = "";
        relay_pump();
        bool acked = W->q[0].acked;
        card_back();
        W->q[0].tries = 0;
        relay_pump();
        if (relay_empty()) { peer_text("later1", "a later message"); relay_pump(); }
        user_text("own later");
        app_settle();
        peer_read();
        snap_take(&T->s1);
        world_boot();
        snap_take(&T->s2);
        if (T->verbose) snap_print(s->name, &T->s2);
        int old = 0;
        for (int k = 0; k < T->base.n; k++) old += find_line(&T->s2, &T->base.l[k], 0) >= 0;
        bool said = !s->line;
        for (int k = 0; k < T->s2.n; k++) said |= (T->s2.l[k].flags & HISTORY_FLAG_INFO_REC) && s->line && T->s2.l[k].head[0] == s->line[0];
        if (!T->s2.open) snprintf(why, sizeof(why), "the chat does not open");
        else if (!relay_empty()) snprintf(why, sizeof(why), "the chat takes no message any more");
        else if (!s->lost && snap_find(&T->s2, "new", 0) < 0) snprintf(why, sizeof(why), "the message is not in the chat%s", acked ? ", and it was acknowledged" : "");
        else if (snap_find(&T->s2, "later1", 0) < 0) snprintf(why, sizeof(why), "the next message is not in the chat");
        else if (s->lines && old < T->base.n) snprintf(why, sizeof(why), "%d of %d old messages are left", old, T->base.n);
        else if (!said) snprintf(why, sizeof(why), "nothing in the chat says so");
        else if (T->s1.n != T->s2.n) snprintf(why, sizeof(why), "another chat after a restart");
        static fsck_t f;
        env_fsck(&f);
        if (!why[0] && (f.shared || f.freed || f.shorter)) snprintf(why, sizeof(why), "%.150s", f.what);
        printf("%-48s %s%s\n", s->name, why[0] ? "FAIL: " : "ok", why);
        fails += why[0] != 0;
    }
    return fails;
}

/* the same for what the device does itself; pulled: the card was there and
 * does not answer any more */
static void say(const char *name, const char *how, const char *why, int *fails)
{
    char t[80];
    snprintf(t, sizeof(t), "%s%s", name, how);
    printf("%-48s %s%s\n", t, why[0] ? "FAIL: " : "ok", why);
    *fails += why[0] != 0;
}
static int own_situations(void)
{
    static const case_t none = { "sit", "", p_text, op_rx, RX, NULL, NULL, NULL, { 9 } };
    int fails = 0;
    char names[120];
    for (int pulled = 0; pulled < 2; pulled++) {
        const char *how = pulled ? ", card pulled" : ", no card";
        char why[160] = "";
        T->c = &none;

        world_new();
        old_chat(9);
        if (pulled) d_card_gone(); else d_no_card();
        int out = W->on;
        user_text("written without a card");
        user_text("and another");
        app_turn();
        bool early = W->on != out;
        card_back();
        app_settle();
        peer_read();
        world_boot();
        app_settle();
        snap_take(&T->s1);
        if (T->verbose) snap_print("no card while it is written", &T->s1);
        int a = -1, b = -1;
        for (int i = 0; i < T->s1.n; i++) {
            if (strcmp(T->s1.l[i].head, "written without a card") == 0) a = i;
            if (strcmp(T->s1.l[i].head, "and another") == 0) b = i;
        }
        if (early) snprintf(why, sizeof(why), "it went out and was in no chat");
        else if (a < 0 || b != a + 1 || a != T->s1.n - 2) snprintf(why, sizeof(why), "the two are not in the chat, in order");
        else if (T->s1.l[a].st != HISTORY_STATUS_SENT || T->s1.l[b].st != HISTORY_STATUS_SENT) snprintf(why, sizeof(why), "the chat does not say that they went out");
        else if (W->on != out + 2) snprintf(why, sizeof(why), "%d went out, not 2", W->on - out);
        say("messages are written", how, why, &fails);

        world_new();
        old_chat(9);
        W->offline = true;
        user_text("waits");
        W->offline = false;
        if (pulled) d_card_gone(); else d_no_card();
        app_turn();
        card_back();
        app_settle();
        snap_take(&T->s1);
        a = -1;
        for (int i = 0; i < T->s1.n; i++) if (strcmp(T->s1.l[i].head, "waits") == 0) a = i;
        why[0] = '\0';
        if (a < 0 || T->s1.l[a].st != HISTORY_STATUS_SENT) snprintf(why, sizeof(why), "the chat does not say that it went out");
        say("a waiting message goes out", how, why, &fails);

        world_new();
        old_chat(9);
        if (pulled) d_card_gone(); else d_no_card();
        op_clear();
        card_back();
        app_turn();
        snap_take(&T->s1);
        why[0] = '\0';
        if (T->s1.n) snprintf(why, sizeof(why), "%d messages are still there", T->s1.n);
        else if (env_scan(SECRET, names, sizeof(names)) > 0) snprintf(why, sizeof(why), "a text is still in %s", names);
        peer_text("new", "a new message");
        relay_pump();
        snap_take(&T->s1);
        if (!why[0] && T->s1.n != 1) snprintf(why, sizeof(why), "the chat takes no message");
        say("the chat is cleared", how, why, &fails);

        world_new();
        old_chat(2);
        p_timed(0);
        relay_pump();
        user_reads();
        HE->now += 120;
        if (pulled) d_card_gone(); else d_no_card();
        app_turn();
        card_back();
        HE->now += 60;
        app_turn();
        snap_take(&T->s1);
        why[0] = '\0';
        for (int i = 0; i < T->s1.n; i++) if (strstr(T->s1.l[i].head, "TIMEDTEXT")) snprintf(why, sizeof(why), "it is still in the chat");
        if (!why[0] && env_scan("TIMEDTEXT", names, sizeof(names)) > 0) snprintf(why, sizeof(why), "its text is still in %s", names);
        say("a message's time is up", how, why, &fails);
    }

    world_new();
    old_chat(9);
    history_message_t *m = cut_calloc(1, sizeof(*m));
    m->direction = HISTORY_DIR_SENT;
    m->delivery_status = HISTORY_STATUS_PENDING;
    m->timestamp = HE->now;
    snprintf(m->msg_id, sizeof(m->msg_id), "b2xkZXIgZmlybXdh");
    m->text_len = (uint16_t)snprintf(m->text, sizeof(m->text), "waits for nothing");
    smp_history_append(SLOT, m);
    cut_free(m);
    world_boot();
    user_reads();
    snap_take(&T->s1);
    int k = snap_find(&T->s1, "b2xkZXIgZmlybXdh", 0);
    say("a line that waits for nothing", "", k < 0 ? "it is not in the chat" : T->s1.l[k].st != HISTORY_STATUS_FAILED ? "it waits for ever" : "", &fails);
    return fails;
}

/* a few minutes of the App Task: the relay is asked again and again */
static void minutes(int n)
{
    for (int i = 0; i < n * 3; i++) {
        for (int k = 0; k < W->qn; k++) W->q[k].tries = 0;
        relay_pump();
        app_turn();
        HE->now += 20;
    }
}
/* ============================================================
 * The card goes and comes back while the device runs, or another one
 * comes (sg_card.c). Nothing starts anew in between.
 * ============================================================ */

/* the App Task's turns until a card is set up again, or this long */
static void turns(int n)
{
    for (int i = 0; i < n; i++) {
        for (int k = W->qh; k < W->qn; k++) if (W->q[k].tries >= 4) W->q[k].tries = 0;
        relay_pump();
        app_turn();
        HE->now += 5;
    }
}
static void pull(void) { HE->card_gone = true; }
static void put_in(void) { HE->no_card = HE->card_gone = false; }
static bool other_is_whole(void)
{
    char b[16] = "";
    cut_file_t *f = cut_fopen("/sdcard/simplego/data/somebody.dat", "rb");
    if (!f) return false;
    bool ok = cut_fread(b, 1, 15, f) == 15 && memcmp(b, "somebody else's", 15) == 0;
    cut_fclose(f);
    return ok;
}
static int head_count(const snap_t *s, const char *head)
{
    int n = 0;
    for (int i = 0; i < s->n; i++) n += strcmp(s->l[i].head, head) == 0;
    return n;
}
/* the old lines, then these, each once, in this order; "" ends them */
static void want_lines(char *why, size_t cap, const snap_t *s, bool old, const char *const *heads)
{
    if (why[0]) return;
    if (!s->open) { snprintf(why, cap, "the chat does not open"); return; }
    for (int k = 0; old && k < T->base.n; k++) {
        if (find_line(s, &T->base.l[k], 0) < 0) { snprintf(why, cap, "an old message is gone or another one"); return; }
    }
    int at = -1;
    for (; (*heads)[0]; heads++) {
        int n = head_count(s, *heads), i = -1;
        for (int k = 0; k < s->n; k++) if (strcmp(s->l[k].head, *heads) == 0) i = k;
        if (n != 1) { snprintf(why, cap, "\"%s\" is there %d times", *heads, n); return; }
        if (i < at) { snprintf(why, cap, "\"%s\" is not in its place", *heads); return; }
        at = i;
    }
}
static void whole(char *why, size_t cap)
{
    static fsck_t f;
    env_fsck(&f);
    if (!why[0] && (f.shared || f.freed || f.shorter)) snprintf(why, cap, "%.150s", f.what);
}

static int card_situations(void)
{
    static const case_t none = { "sit", "", p_text, op_rx, RX, NULL, NULL, NULL, { 9 } };
    int fails = 0;
    char names[120];
    T->c = &none;
    static const char *const both[] = { "came without a card", "" }, *const mine[] = { "written without a card", "and another", "" };

    /* 0: pulled at rest, 1: a transfer notices first, 2: none at the start */
    for (int how = 0; how < 3; how++) {
        static const char *const H[] = { ", pulled at rest", ", pulled in use", ", none at the start" };
        char why[160] = "";
        world_new();
        HE->tells = true;
        old_chat(9);
        p_file_there(1);
        uint32_t id = 0;
        sg_vault_write(&id, "A note", "its text");
        snap_take(&T->base);
        int out = W->on;
        if (how < 2) pull();
        else { HE->no_card = true; world_boot(); }
        if (how == 0) turns(3);
        peer_text("new", "came without a card");
        user_text("written without a card");
        user_text("and another");
        turns(8);
        if (W->on != out) snprintf(why, sizeof(why), "a message went out and is in no chat");
        if (relay_empty()) snprintf(why, sizeof(why), "acknowledged without a card");
        if (!why[0] && card_state() == SG_SD_OK) snprintf(why, sizeof(why), "the user is not told");
        put_in();
        turns(8);
        app_settle();
        snap_take(&T->s1);
        if (!why[0] && card_state() != SG_SD_OK) snprintf(why, sizeof(why), "the card is not set up again");
        want_lines(why, sizeof(why), &T->s1, true, both);
        want_lines(why, sizeof(why), &T->s1, true, mine);
        if (!why[0] && W->on != out + 2 + 1) snprintf(why, sizeof(why), "%d went out, not 3", W->on - out);
        char ti[SG_NOTE_TITLE_MAX], tx[64];
        if (!why[0]) files_check(why, sizeof(why), true, false);
        if (!why[0] && sg_vault_read(id, ti, sizeof(ti), tx, sizeof(tx), NULL) != 0) snprintf(why, sizeof(why), "the note does not open");
        world_boot();
        snap_take(&T->s2);
        if (!why[0] && T->s1.n != T->s2.n) snprintf(why, sizeof(why), "another chat after a restart");
        whole(why, sizeof(why));
        say("the card comes back", H[how], why, &fails);
    }

    /* it goes and comes many times while messages go both ways */
    {
        char why[160] = "", t[40];
        world_new();
        HE->tells = true;
        old_chat(4);
        snap_take(&T->base);
        for (int i = 0; i < 12; i++) {
            snprintf(names, sizeof(names), "r%d", i);
            snprintf(t, sizeof(t), "round %d", i);
            peer_text(names, t);
            snprintf(t, sizeof(t), "answer %d", i);
            if (i % 3 != 2) pull();
            user_text(t);
            turns(1 + i % 4);
            put_in();
            turns(1 + i % 5);
        }
        turns(8);
        app_settle();
        snap_take(&T->s1);
        for (int i = 4; i < 12 && !why[0]; i++) {        /* the last 20 are loaded: these and their answers */
            snprintf(t, sizeof(t), "round %d", i);
            if (head_count(&T->s1, t) != 1) snprintf(why, sizeof(why), "\"%s\" is there %d times", t, head_count(&T->s1, t));
            snprintf(t, sizeof(t), "answer %d", i);
            if (head_count(&T->s1, t) != 1) snprintf(why, sizeof(why), "\"%s\" is there %d times", t, head_count(&T->s1, t));
        }
        if (!why[0] && T->s1.total != T->base.total + 24) snprintf(why, sizeof(why), "%u messages, not %u", T->s1.total, T->base.total + 24u);
        whole(why, sizeof(why));
        say("the card goes and comes again and again", "", why, &fails);
    }

    /* another card, then the first one again */
    for (int older = 0; older < 2; older++) {
        static const char *const first[] = { "on the first card", "" }, *const second[] = { "on the other card", "" },
                          *const last[] = { "back again", "" };
        char why[160] = "";
        world_new();
        HE->tells = true;
        old_chat(9);
        p_file_there(1);
        uint32_t id = 0;
        sg_vault_write(&id, "A note", "its text");
        snap_take(&T->base);
        peer_text("a", "on the first card");
        turns(2);
        pull();
        env_other_card();
        if (older) turns(3);                /* noticed before the other one is in; else it is only another one */
        put_in();
        if (!older) HE->lost = true;        /* the transfer that failed in between */
        turns(6);
        peer_text("b", "on the other card");
        turns(3);
        user_text("own on the other card");
        turns(3);
        app_settle();
        snap_take(&T->s1);
        if (!T->s1.open || T->s1.n != 2) snprintf(why, sizeof(why), "%d messages on the other card, not 2", T->s1.n);
        want_lines(why, sizeof(why), &T->s1, false, second);
        if (!why[0] && !other_is_whole()) snprintf(why, sizeof(why), "what was on the other card is gone");
        if (!why[0] && env_scan("on the first card", names, sizeof(names)) > 0) snprintf(why, sizeof(why), "a text of the first card is on it");
        sg_files_node_t *f = cut_calloc(64, sizeof(*f));
        if (!why[0] && sg_files_recent(f, 64) != 0) snprintf(why, sizeof(why), "the Vault lists files of the first card");
        if (!why[0] && sg_files_list(SG_AREA_NOTES, 0, f, 64) != 0) snprintf(why, sizeof(why), "the Vault lists notes of the first card");
        cut_free(f);
        whole(why, sizeof(why));
        pull();
        env_other_card();
        turns(3);
        put_in();
        turns(6);
        peer_text("c", "back again");
        turns(3);
        snap_take(&T->s2);
        want_lines(why, sizeof(why), &T->s2, true, first);
        want_lines(why, sizeof(why), &T->s2, true, last);
        if (!why[0]) files_check(why, sizeof(why), true, false);
        char ti[SG_NOTE_TITLE_MAX], tx[64];
        if (!why[0] && sg_vault_read(id, ti, sizeof(ti), tx, sizeof(tx), NULL) != 0) snprintf(why, sizeof(why), "the note does not open");
        whole(why, sizeof(why));
        say("another card, and the first one again", older ? "" : ", at once", why, &fails);
    }

    /* texts written without a card, in a long chat: each gets its line
     * without a look through all of it (six seconds each on the board) */
    {
        char why[160] = "", t[40];
        world_new();
        HE->tells = true;
        old_chat(9);
        for (int i = 0; i < 400; i++) {
            snprintf(names, sizeof(names), "l%d", i);
            peer_text(names, "one of many");
            relay_pump();
            if (i % 50 == 0) { user_text("own in between"); app_settle(); peer_read(); }
            W->qn = W->qh = W->on = 0;
            W->mem_n = 0;
        }
        W->on = 0;
        HE->now += 7200;
        W->offline = true;
        pull();
        turns(3);
        for (int i = 0; i < 4; i++) { snprintf(t, sizeof(t), "without a card %d", i); user_text(t); }
        turns(2);
        HE->card_reads = 0;
        put_in();
        turns(4);
        long reads = HE->card_reads;
        W->offline = false;
        app_settle();
        snap_take(&T->s1);
        for (int i = 0; i < 4 && !why[0]; i++) {
            snprintf(t, sizeof(t), "without a card %d", i);
            if (head_count(&T->s1, t) != 1) snprintf(why, sizeof(why), "\"%s\" is there %d times", t, head_count(&T->s1, t));
        }
        if (!why[0] && reads > 900) snprintf(why, sizeof(why), "%ld sectors were read for four lines", reads);
        whole(why, sizeof(why));
        say("texts without a card, in a long chat", "", why, &fails);
    }

    /* a file and a text wait for the network, another card, and the network
     * comes. The other card has a file with the same number. how: noticed
     * while the device runs, or it was switched off meanwhile */
    for (int how = 0; how < 2; how++) {
        char why[160] = "", id[17] = "";
        world_new();
        HE->tells = true;
        old_chat(4);
        with_file("f0", "witness.txt", 1);
        uint32_t item = item_named("witness.txt");
        W->offline = true;
        user_text("waits for the network");
        if (!user_file(item, id)) snprintf(why, sizeof(why), "the file is not queued");
        turns(2);
        pull();
        env_other_card();
        if (!how) turns(3);
        put_in();
        if (how) world_boot();
        turns(4);
        with_file("g0", "strange.txt", 7);
        if (!why[0] && item_named("strange.txt") != item) snprintf(why, sizeof(why), "the test: the numbers differ");
        W->offline = false;
        for (int i = 0; i < 6; i++) { turns(2); HE->now += 61; }
        if (!why[0] && W->ups) snprintf(why, sizeof(why), "a file of the other card went to the contact");
        pull();
        env_other_card();
        if (!how) turns(3);
        put_in();
        if (how) world_boot();
        for (int i = 0; i < 6; i++) { turns(2); HE->now += 61; }
        user_reads();
        snap_take(&T->s1);
        int k = -1, f = snap_find(&T->s1, id, 0);
        for (int i = 0; i < T->s1.n; i++) if (strstr(T->s1.l[i].head, "waits for the network")) k = i;
        if (!why[0] && k < 0) snprintf(why, sizeof(why), "the text is not in the chat of its card");
        else if (!why[0] && T->s1.l[k].st != HISTORY_STATUS_SENT) snprintf(why, sizeof(why), "a text that was sent shows \"not sent\"");
        else if (!why[0] && (W->ups != 1 || W->up_first != 1 || W->up_size != 9000)) snprintf(why, sizeof(why), "%d file(s) went, the last begins with %d", W->ups, W->up_first);
        else if (!why[0] && (f < 0 || T->s1.l[f].st != HISTORY_STATUS_SENT)) snprintf(why, sizeof(why), "the file is not shown as sent");
        whole(why, sizeof(why));
        say("a file and a text wait, another card", how ? ", switched off" : "", why, &fails);
    }

    /* a file waits, and the card is out while the network comes, or goes
     * while the file is read for the server */
    for (int how = 0; how < 2; how++) {
        char why[160] = "", id[17] = "";
        world_new();
        HE->tells = true;
        old_chat(4);
        with_file("f0", "witness.txt", 1);
        W->offline = true;
        if (!user_file(item_named("witness.txt"), id)) snprintf(why, sizeof(why), "the file is not queued");
        turns(2);
        if (how) W->up_pull = true;
        else pull();
        W->offline = false;
        if (how) {
            turns(1);
            pull();
        }
        for (int i = 0; i < 6; i++) { turns(2); HE->now += 61; }
        put_in();
        for (int i = 0; i < 6; i++) { turns(2); HE->now += 61; }
        snap_take(&T->s1);
        int f = snap_find(&T->s1, id, 0);
        if (!why[0] && (W->ups != 1 || W->up_first != 1)) snprintf(why, sizeof(why), "%d file(s) went", W->ups);
        else if (!why[0] && (f < 0 || T->s1.l[f].st != HISTORY_STATUS_SENT)) snprintf(why, sizeof(why), "the file is not shown as sent");
        say(how ? "a file goes, the card is pulled while it is read" : "a file waits, the card is out when the network comes", "", why, &fails);
    }

    /* a disappearing message whose time is up while another card is in */
    {
        char why[160] = "";
        world_new();
        HE->tells = true;
        old_chat(2);
        p_timed(0);
        relay_pump();
        user_reads();
        pull();
        env_other_card();
        turns(3);
        put_in();
        turns(4);
        HE->now += 400;
        turns(3);
        pull();
        env_other_card();
        turns(3);
        put_in();
        turns(12);
        snap_take(&T->s1);
        for (int i = 0; i < T->s1.n; i++) if (strstr(T->s1.l[i].head, "TIMEDTEXT")) snprintf(why, sizeof(why), "it is still in the chat");
        if (!why[0] && env_scan("TIMEDTEXT", names, sizeof(names)) > 0) snprintf(why, sizeof(why), "its text is still in %s", names);
        say("its time is up while another card is in", "", why, &fails);
    }

    /* pulled at every write of a change that needs more room, then another
     * card, then the first one: the change is finished there */
    {
        char why[160] = "";
        int runs = 0;
        for (long k = 0; k < 80 && !why[0]; k++) {
            world_new();                    /* no way back with two cards */
            HE->tells = true;
            old_chat(9);
            snap_take(&T->base);
            p_edit_long(9);
            HE->steps = 0;
            HE->at = k;
            HE->mode = CUT_ERR_CARD;
            relay_pump();
            HE->mode = CUT_NONE;
            if (!HE->card_gone) break;
            runs++;
            env_other_card();
            turns(3);
            put_in();
            turns(4);
            peer_text("b", "on the other card");
            change("x.msg.update", "b", ",\"content\":{\"type\":\"text\",\"text\":\"changed on the other card, and longer than it was before\"}");
            turns(3);
            pull();
            env_other_card();
            turns(3);
            put_in();
            turns(6);
            peer_text("c", "back again");
            turns(3);
            snap_take(&T->s1);
            int same = 0, info = 0;
            for (int i = 0; i < T->base.n; i++) same += find_line(&T->s1, &T->base.l[i], 0) >= 0;
            for (int i = 0; i < T->s1.n; i++) info += (T->s1.l[i].flags & HISTORY_FLAG_INFO_REC) != 0;
            if (!T->s1.open) snprintf(why, sizeof(why), "write %ld: the chat does not open", k);
            else if (same < T->base.n - 1 || info) snprintf(why, sizeof(why), "write %ld: %d of %d old messages are left, %d line(s) of the device", k, same, T->base.n, info);
            else if (snap_find(&T->s1, "c", 0) < 0) snprintf(why, sizeof(why), "write %ld: the next message is not in the chat", k);
            whole(why, sizeof(why));
        }
        if (!why[0] && runs < 5) snprintf(why, sizeof(why), "only %d runs", runs);
        say("pulled during a change, another card, back", "", why, &fails);
    }

    /* what was deleted while another card was in must not come back */
    {
        char why[160] = "";
        world_new();
        HE->tells = true;
        old_chat(9);
        pull();
        env_other_card();
        turns(3);
        put_in();
        turns(4);
        op_clear();
        turns(4);
        pull();
        env_other_card();
        turns(3);
        put_in();
        turns(6);
        snap_take(&T->s1);
        if (T->s1.n) snprintf(why, sizeof(why), "%d messages are there again", T->s1.n);
        else if (env_scan(SECRET, names, sizeof(names)) > 0) snprintf(why, sizeof(why), "a text is still in %s", names);
        peer_text("new", "a new message");
        turns(3);
        snap_take(&T->s1);
        if (!why[0] && T->s1.n != 1) snprintf(why, sizeof(why), "the chat takes no message");
        say("cleared while another card was in", "", why, &fails);
    }

    /* a lock or a restart between a file and its description, and the card
     * that held the first part comes back only later */
    for (int how = 0; how < 2; how++) {
        char why[160] = "";
        world_new();
        HE->tells = true;
        old_chat(2);
        with_file("f0", "witness.txt", 1);
        file_msg_parts("f1", "second.txt");
        int all = W->qn;
        W->qn = 1;
        relay_pump();
        if (how) pull(); else world_boot();
        W->qn = 2;
        turns(4);
        put_in();
        turns(4);
        W->qn = all;
        world_boot();
        if (how) {                          /* the last part comes while another card is in */
            pull();
            env_other_card();
            turns(3);
            put_in();
            turns(1);
            pull();
            env_other_card();
            turns(3);
            put_in();
        }
        turns(6);
        if (!relay_empty()) snprintf(why, sizeof(why), "the relay keeps a message");
        else files_check(why, sizeof(why), false, true);
        if (!why[0] && env_has("fwait")) snprintf(why, sizeof(why), "it still counts as waiting");
        say("a file's description comes after a restart", how ? ", without a card" : "", why, &fails);
    }
    return fails;
}

static int line_at(const snap_t *s, const char *head)
{
    for (int i = 0; i < s->n; i++) if (strcmp(s->l[i].head, head) == 0) return i;
    return -1;
}
static bool says(const snap_t *s, char kind)
{
    for (int i = 0; i < s->n; i++) if ((s->l[i].flags & HISTORY_FLAG_INFO_REC) && s->l[i].head[0] == kind) return true;
    return false;
}

/* damage that stays: a file whose clusters an old cut freed, a bad sector.
 * One chat must not stand still for ever because of it */
static int lasting_situations(void)
{
    static const case_t none = { "sit", "", p_text, op_rx, RX, NULL, NULL, NULL, { 9 } };
    int fails = 0;
    T->c = &none;
    static const struct { const char *name; int longs, texts, sector; bool freed; bool keeps_all; } S[] = {
        { "the chat's file on freed clusters, two of them", 6, 3, -1, true, false },
        { "the chat's file on a freed cluster, full",       5, 9, -1, true, true },
        { "a bad sector in the chat's file",                2, 9, 20, false, false },
        { "a bad first sector of the chat's file",          0, 9, 0, false, false },
    };
    for (size_t i = 0; i < sizeof(S) / sizeof(S[0]); i++) {
        char why[160] = "", id[16];
        world_new();
        old_chat(2);
        char *t = calloc(1, 12001);             /* not of the device: a restart leaves it */
        for (int k = 0; k < 12000; k++) t[k] = (char)('a' + k % 26);
        for (int k = 0; k < S[i].longs; k++) {
            snprintf(id, sizeof(id), "big%d", k);
            peer_text(id, t);
            relay_pump();
            W->qn = W->qh = 0;
        }
        for (int k = 0; k < S[i].texts; k++) {
            snprintf(id, sizeof(id), "s%d", k);
            peer_text(id, k % 2 ? "one" : "another");
            relay_pump();
            W->qn = W->qh = 0;
        }
        chat_file();
        const char *n83 = strrchr(s_bin, '/') + 1;
        long size = env_file_size(n83);
        /* up to the end of the cluster: the next message does not fit */
        for (int k = 0; S[i].keeps_all && size < 65536 - 900; k++) {
            t[2000] = '\0';
            snprintf(id, sizeof(id), "f%d", k);
            peer_text(id, size < 65536 - 3000 ? t : "a bit");
            relay_pump();
            W->qn = W->qh = 0;
            size = env_file_size(n83);
        }
        t[2000] = 'a' + 2000 % 26;
        snap_take(&T->base);
        if (S[i].freed) env_free_chain(n83);
        if (S[i].sector >= 0) env_bad_sector(n83, (uint32_t)S[i].sector * 512, 0);
        world_boot();
        t[1000] = '\0';
        peer_text("new", t);
        free(t);
        user_text("written meanwhile");
        minutes(4);
        peer_text("later1", "a later message");
        minutes(2);
        world_boot();
        app_settle();
        snap_take(&T->s2);
        if (T->verbose) snap_print(S[i].name, &T->s2);
        static fsck_t f;
        env_fsck(&f);
        int old = 0;
        for (int k = 0; k < T->base.n; k++) old += find_line(&T->s2, &T->base.l[k], 0) >= 0;
        int own = line_at(&T->s2, "written meanwhile");
        if (!T->s2.open) snprintf(why, sizeof(why), "the chat does not open");
        else if (!relay_empty() || snap_find(&T->s2, "new", 0) < 0 || snap_find(&T->s2, "later1", 0) < 0) snprintf(why, sizeof(why), "the chat takes no message any more");
        else if (own < 0 || T->s2.l[own].st != HISTORY_STATUS_SENT) snprintf(why, sizeof(why), "an own message does not go out");
        else if (!S[i].keeps_all && !says(&T->s2, 'H') && !says(&T->s2, 'X')) snprintf(why, sizeof(why), "nothing in the chat says that something is missing");
        else if (S[i].keeps_all && old < T->base.n - 3) snprintf(why, sizeof(why), "%d of %d old messages are left", old, T->base.n);
        else if (f.shared || f.freed || f.shorter) snprintf(why, sizeof(why), "%.150s", f.what);
        say(S[i].name, "", why, &fails);
    }

    /* the Vault's index cannot be written where it lies */
    char why[160] = "", p[48];
    world_new();
    old_chat(1);
    p_file_there(1);
    path_of(p, "files.bin");
    env_bad_sector(strrchr(p, '/') + 1, 0, 0);
    op_file_move();
    sg_files_rename(T->item, "renamed.txt");
    world_boot();
    with_file("f2", "third.txt", 3);
    world_boot();
    sg_files_node_t n;
    if (files_check(why, sizeof(why), true, false) == 0 &&
        (sg_files_get(T->item, &n) != SG_FILES_OK || n.parent != T->folder || strcmp(n.name, "renamed.txt") != 0 || !item_reads(item_named("third.txt"), 3)))
        snprintf(why, sizeof(why), "a change is not there");
    say("the index on a bad sector", "", why, &fails);

    /* a clearing that does not get to its end: what comes later must stay */
    world_new();
    old_chat(9);
    with_file("f0", "witness.txt", 1);
    path_of(p, "files.bin");
    env_bad_sector(strrchr(p, '/') + 1, 0, 0);
    path_of(p, "files.old");
    env_bad_sector(strrchr(p, '/') + 1, 0, 1);
    op_clear();
    peer_text("new", "a new message");
    user_text("written after it");
    minutes(1);
    memset(HE->bad_sec, 0, sizeof(HE->bad_sec));
    world_boot();
    minutes(1);
    world_boot();
    snap_take(&T->s2);
    why[0] = '\0';
    if (snap_find(&T->s2, "new", 0) < 0 || line_at(&T->s2, "written after it") < 0) snprintf(why, sizeof(why), "a message that came after the clearing is gone");
    else if (T->s2.n != 2) snprintf(why, sizeof(why), "%d lines, not 2", T->s2.n);
    say("a clearing that stops half way, then messages", "", why, &fails);
    return fails;
}

/* and for the Vault's index and the long names: what an old rename left */
static int vault_situations(void)
{
    static const char *const name[3] = { "the index, first half of a rename done", "the index, second half of a rename done",
                                         "the long names, a rename half done" };
    static const case_t none = { "sit", "", p_file_there, op_rx, OWN, NULL, v_file_there, NULL, { 1 } };
    int fails = 0;
    T->c = &none;
    for (int i = 0; i < 3; i++) {
        char why[160] = "", nam[48], nmt[48];
        world_new();
        old_chat(1);
        p_file_there(1);
        op_file_name();                 /* a long one */
        if (i < 2) {
            old_index_save(i + 1);
        } else {
            path_of(nam, "files.nam");
            path_of(nmt, "files.nmt");
            other_files(900, 40);
            copy_of(nam, nmt);
            cut_remove(nam);
            other_files(950, 40);
            half_rename(nmt, nam);
        }
        world_boot();
        /* the next changes of the index and new files on the card */
        op_file_move();
        with_file("f2", "third.txt", 3);
        uint32_t id = 0;
        sg_vault_write(&id, "A note", "its text");
        world_boot();
        static fsck_t f;
        env_fsck(&f);
        sg_files_node_t n;
        uint32_t third = item_named("third.txt");
        if (f.shared || f.freed || f.shorter) snprintf(why, sizeof(why), "%.150s", f.what);
        else if (files_check(why, sizeof(why), true, false) != 0) {}
        else if (sg_files_get(T->item, &n) != SG_FILES_OK || strlen(n.name) < 64) snprintf(why, sizeof(why), "the long name is gone");
        else if (n.parent != T->folder) snprintf(why, sizeof(why), "the next change is not there");
        else if (!third || !item_reads(third, 3)) snprintf(why, sizeof(why), "the next file is not there");
        printf("%-48s %s%s\n", name[i], why[0] ? "FAIL: " : "ok", why);
        fails += why[0] != 0;
    }
    return fails;
}

/* A change of a message is cut at every write. Then an older firmware starts:
 * it knows nothing of the record "hr_XX" and appends a message at the end of
 * the file, with the header's count as its number (main 9d876c71,
 * history_append). Then this firmware starts again, and that start is cut,
 * or fails to write, once more. Nothing of what the older firmware stored may
 * be damaged, and no message may be half changed. */
typedef struct {
    long n;
    uint32_t no;                /* its number */
    uint8_t b[4000], key[32];
} older_rec_t;

typedef struct { const char *what, *id; int len; void (*before)(void); } older_op_t;

typedef struct {
    const older_op_t *op;
    older_rec_t o;
    snap_t was, s;
    long runs, gone, other, lines, lost, unfinished, left, j, total, at, at2;
    int mode2, len, n;
    char json[7000];
} older_t;

static long file_size(void)
{
    struct stat st;
    return cut_stat(s_bin, &st) == 0 ? st.st_size : -1;
}

/* a message's record as the older firmware makes it */
static void older_make(older_rec_t *o, int len)
{
    uint8_t h[32], mk[32];
    size_t mkn = 0;
    static const char info[] = "simplego-hist-v3-424242424242";
    chat_file();                /* a restart forgets it */
    long was = file_size();
    history_message_t *m = cut_calloc(1, sizeof(*m));
    m->direction = HISTORY_DIR_RECEIVED;
    m->timestamp = 1798297777;
    snprintf(m->msg_id, sizeof(m->msg_id), "older");
    memset(m->text, 'o', (size_t)len);
    m->text_len = (uint16_t)len;
    if (smp_history_append(SLOT, m) != ESP_OK) { printf("the older firmware's message\n"); exit(3); }
    cut_free(m);
    o->n = file_size() - was;
    if (o->n <= 0 || o->n > (long)sizeof(o->b)) { printf("the older firmware's record: %ld\n", o->n); exit(3); }
    cut_file_t *f = cut_fopen(s_bin, "rb");
    cut_fread(h, 1, 32, f);
    cut_fseek(f, was, SEEK_SET);
    cut_fread(o->b, 1, (size_t)o->n, f);
    cut_fclose(f);
    o->no = (uint32_t)(h[6] - 1);
    smp_storage_load_blob("hist_mk", mk, 32, &mkn);
    sg_hkdf_sha256(h + 13, 16, mk, 32, (const uint8_t *)info, strlen(info), o->key, 32);
}

/* the older firmware: one start, one message */
static void older_run(older_rec_t *o)
{
    env_boot();
    chat_file();
    uint8_t h[32], aad[5] = { 3, 0, 0, 0, (uint8_t)o->no };
    cut_file_t *f = cut_fopen(s_bin, "r+b");
    cut_fread(h, 1, 32, f);
    if (sg_aes256gcm_decrypt(o->key, o->b + 3, 12, aad, 5, o->b + 15, (size_t)o->n - 31, o->b + o->n - 16, o->b + 15) != 0) { printf("not opened\n"); exit(3); }
    o->no = aad[4] = h[6];
    sg_aes256gcm_encrypt(o->key, o->b + 3, 12, aad, 5, o->b + 15, (size_t)o->n - 31, o->b + 15, o->b + o->n - 16);
    cut_fseek(f, 0, SEEK_END);
    cut_fwrite(o->b, 1, (size_t)o->n, f);
    h[6]++;
    h[8]++;
    cut_fseek(f, 0, SEEK_SET);
    cut_fwrite(h, 1, 32, f);
    cut_fclose(f);
}

static bool on_record(void)
{
    for (int i = 0; i < KV_MAX; i++) if (HE->kv[i].v && strcmp(HE->kv[i].k, "hr_05") == 0) return true;
    return false;
}

static void older_op(older_t *t)
{
    if (t->op->id) relay_pump();
    else { world_boot(); snap_take(&t->s); }    /* the first look at the chat */
}

static bool older_made(const older_t *t)
{
    if (!t->op->id) return true;
    int k = snap_find(&t->s, t->op->id, 0);
    return k >= 0 && (t->op->len ? t->s.l[k].head[0] == 'e' && (t->s.l[k].flags & HISTORY_FLAG_EDITED) : (t->s.l[k].flags & HISTORY_FLAG_DELETED) != 0);
}

/* t->at: where the change is cut; t->mode2, at2: what happens to the start
 * after it; older: how often the older firmware starts */
static void older_one(older_t *t, int older)
{
    world_rollback();
    if (t->op->id) world_boot();
    HE->steps = 0;
    HE->mode = t->at & 1 ? CUT_HALF : CUT_WHOLE;
    HE->at = t->at / 2;
    HE->armed = true;
    if (__builtin_setjmp(HE->jb) == 0) older_op(t);
    HE->armed = false;
    HE->mode = CUT_NONE;
    const bool rec = on_record();
    t->n = 0;
    if (older) { older_run(&t->o); t->n++; }
    if (t->mode2 != CUT_NONE) {
        HE->steps = 0;
        HE->mode = t->mode2;
        HE->at = t->at2;
        HE->armed = true;
        if (__builtin_setjmp(HE->jb) == 0) { world_boot(); snap_take(&t->s); }
        HE->armed = false;
        HE->mode = CUT_NONE;
        if (older > 1) { older_run(&t->o); t->n++; }
    }
    HE->steps = 0;
    world_boot();
    snap_take(&t->s);
    t->total = HE->steps;
    t->left += rec;
    t->runs++;
    snap_t *s = &t->s;
    if (T->verbose) { printf("   -- %s, cut %ld%s, older firmware %d times with %d, then mode %d at %ld\n", t->op->what, t->at, rec ? " (on record)" : "", older, t->len, t->mode2, t->at2); snap_print("this firmware again", s); }
    bool there = s->open, all = s->open;
    for (int i = 0; i < t->n; i++) {
        const line_t *l = &s->l[t->was.n + i];
        there = there && t->was.n + i < s->n && strcmp(l->id, "older") == 0 && l->head[0] == 'o' && !(l->flags & HISTORY_FLAG_REMOVED);
    }
    t->gone += !there;
    if (T->verbose && !there) printf("   ** its message is gone\n");
    for (int i = 0; i < t->was.n; i++) {
        const line_t *l = &t->was.l[i];
        if (t->op->id && strcmp(l->id, t->op->id) == 0) all = all && snap_find(s, t->op->id, 0) == i;
        else all = all && i < s->n && same_line(&s->l[i], l) && same_form(&s->l[i], l);
    }
    t->other += !all;
    t->lines += s->n != t->was.n + t->n;
    /* what was decided is finished by the start alone */
    if (rec && !older) t->unfinished += !older_made(t);
    /* the relay repeats the change if it was not acknowledged */
    for (int i = 0; i < W->qn; i++) W->q[i].tries = 0;
    relay_pump();
    peer_text("later1", "a later message");
    relay_pump();
    world_boot();
    snap_take(s);
    t->lost += !older_made(t) || snap_find(s, "later1", 0) < 0 || (there && t->n && snap_find(s, "older", 0) < 0);
}

static int older_situations(int only)
{
    static const case_t none = { "sit", "", p_text, op_rx, RX, NULL, NULL, NULL, { 9 } };
    static const older_op_t OP[] = {
        { "the last message gets longer",        "m8", 300, NULL },
        { "the last message gets much longer",   "m8", 5000, NULL },
        { "the last message gets shorter",       "m8", 2, NULL },
        { "the last message is deleted",         "m8", 0, NULL },
        { "a message in the middle gets longer", "m4", 300, NULL },
        { "one in the middle, much longer",      "m4", 5000, NULL },
        { "one in the middle gets shorter",      "m4", 2, NULL },
        { "one in the middle is deleted",        "m4", 0, NULL },
        { "messages get their right numbers",    NULL, 0, d_shifted },
    };
    static const int LEN[] = { 0, 1, 120, 900 };        /* 0: no older firmware */
    int fails = 0;
    T->c = &none;
    older_t *t = calloc(1, sizeof(*t));
    for (size_t c = 0; c < sizeof(OP) / sizeof(OP[0]); c++) {
        if (only >= 0 && (size_t)only != c) continue;
        t->op = &OP[c];
        t->runs = t->gone = t->other = t->lines = t->lost = t->unfinished = t->left = 0;
        for (size_t l = 0; l < sizeof(LEN) / sizeof(LEN[0]); l++) {
            t->len = LEN[l];
            world_new();
            old_chat(9);
            snap_take(&t->was);
            if (OP[c].before) {
                chat_file();
                OP[c].before();
            } else if (OP[c].len) {
                char *j = t->json;
                j += sprintf(j, "{\"v\":\"1-16\",\"msgId\":\"chg\",\"event\":\"x.msg.update\",\"params\":{\"msgId\":\"%s\",\"content\":{\"type\":\"text\",\"text\":\"", OP[c].id);
                memset(j, 'e', (size_t)OP[c].len);
                strcpy(j + OP[c].len, "\"}}}");
                peer_say(t->json, 2900, 0, NULL);
            } else {
                change("x.msg.del", OP[c].id, "");
            }
            world_base();
            world_rollback();
            world_boot();
            if (t->len) older_make(&t->o, t->len);
            world_rollback();
            if (OP[c].id) world_boot();
            HE->steps = 0;
            older_op(t);
            const long total = HE->steps;
            for (t->at = 0; t->at <= 2 * total; t->at++) {
                t->mode2 = CUT_NONE;
                long rec = t->left;
                older_one(t, t->len != 0);
                if (rec == t->left || t->len == 1 || (t->len == 900 && !T->more)) continue;
                const long again = t->total;
                const int step = T->more ? 1 : 3;
                static const int M[] = { CUT_WHOLE, CUT_HALF, CUT_ERR_ONE, CUT_ERR_CARD };
                for (size_t m = 0; m < sizeof(M) / sizeof(M[0]); m++) {
                    for (t->at2 = (t->at + (long)m) % step; t->at2 < again; t->at2 += step) {
                        t->mode2 = M[m];
                        older_one(t, t->len != 0);
                        if (t->len) older_one(t, 2);
                    }
                }
            }
        }
        long bad = t->gone + t->other + t->lines + t->lost + t->unfinished;
        printf("older firmware: %-36s %6ld runs, %5ld on record: ", OP[c].what, t->runs, t->left);
        if (bad) printf("FAIL: its message gone %ld, others %ld, lines %ld, not finished %ld, not changed in the end %ld\n", t->gone, t->other, t->lines, t->unfinished, t->lost);
        else if (!t->left) { printf("FAIL: the change never was on record\n"); bad = 1; }
        else printf("ok\n");
        fflush(stdout);
        fails += bad != 0;
    }
    free(t);
    return fails;
}

static const char *const MODES[] = { "cut", "error, goes on", "error, restart", "cut twice", "a record unread", "a record dropped" };

static int run_case(const case_t *c, int group)
{
    T->c = c;
    long sectors = 0, records = 0, runs = 0;
    int lens = 0;
    memset(T->all_bad, 0, sizeof(T->all_bad));
    memset(T->why, 0, sizeof(T->why));
    int more[] = { 1, 5, 10, 14, 19, 27, 34, 45 };
    for (int li = 0; li < 14; li++) {
        int m = li < 6 ? c->len[li] : T->more && c->len[1] ? more[li - 6] : 0;
        if (m == 0) { if (li < 6) { li = 5; if (!T->more || !c->len[1]) break; } continue; }
        if (m < 0) m = 0;
        if (m && m < c->len[0]) continue;
        T->m = m;
        world_new();
        old_chat(m);
        c->prep(m);
        if (W->peer_bad) { printf("the case itself is broken\n"); exit(3); }
        world_base();
        T->total = reference();
        sectors += HE->n_sector; records += HE->n_record; lens++;
        memset(T->bad, 0, sizeof(T->bad));
        T->bad[0] = T->ref_differs;
        T->runs = 0;
        /* Phone 38, addendum 1: what cannot be read is not empty */
        for (long k = 0; k < KV_MAX && group >= 4; k++) {
            if (!HE->kv0[k].v) continue;
            if (group == 5) { run_one(CUT_RD_GONE, k, false, -1); continue; }
            for (int late = 0; late < 2; late++) { run_one(CUT_RD_ERR, k, late, -1); run_one(CUT_RD_MEM, k, late, -1); }
        }
        for (long k = 0; k < T->total && group < 4; k++) {
            if (group == 0) { run_one(CUT_WHOLE, k, false, -1); run_one(CUT_HALF, k, false, -1); }
            else if (group == 1) { run_one(CUT_ERR_ONE, k, true, -1); run_one(CUT_ERR_ALL, k, true, -1); run_one(CUT_ERR_CARD, k, true, -1); run_one(CUT_ERR_SAME, k, true, -1); }
            else if (group == 2) { run_one(CUT_ERR_ONE, k, false, -1); run_one(CUT_ERR_ALL, k, false, -1); run_one(CUT_ERR_CARD, k, false, -1); run_one(CUT_ERR_SAME, k, false, -1); }
            else {
                int step = T->more ? 1 : 3;
                for (long j = k % step; j < 60; j += step) run_one(j & 1 ? CUT_HALF : CUT_WHOLE, k, false, j);
            }
        }
        runs += T->runs;
        for (int i = 0; i < 9; i++) T->all_bad[i] += T->bad[i];
    }
    long sum = 0;
    for (int i = 0; i < 9; i++) sum += T->all_bad[i];
    printf("%-32s %-15s %3ld+%-2ld %6ld |", c->name, MODES[group], sectors / lens, records / lens, runs);
    for (int i = 1; i < 9; i++) printf(" %5ld", T->all_bad[i]);
    printf(" %5ld  %s\n", T->all_bad[0], sum ? "" : "ok");
    for (int i = 0; i < 9 && sum && !T->report; i++) if (T->why[i][0]) printf("       rule %c: %s\n", i ? '0' + i : 'S', T->why[i]);
    for (int k = 0; k < 64 && T->rec_bad[k].k[0]; k++) {
        printf("       without \"%s\": rule", T->rec_bad[k].k);
        for (int i = 0; i < 9; i++) if (T->rec_bad[k].rules >> i & 1) printf(" %c", i ? '0' + i : 'S');
        printf("\n");
    }
    memset(T->rec_bad, 0, sizeof(T->rec_bad));
    fflush(stdout);
    return sum ? 1 : 0;
}

int main(int argc, char **argv)
{
    env_init();
    T = calloc(1, sizeof(*T));
    int fails = 0, groups = 31, named = 0;
    bool sit = false, older = false;
    int only = -1;                  /* "older3": this one of them */
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-v") == 0) T->verbose = HE->verbose = true;
        else if (strcmp(argv[i], "-report") == 0) T->report = true;
        else if (strcmp(argv[i], "-more") == 0) T->more = true;
        else if (strncmp(argv[i], "-g", 2) == 0) groups = atoi(argv[i] + 2);
        else { named++; sit |= strcmp(argv[i], "situations") == 0; older |= strncmp(argv[i], "older", 5) == 0; if (strncmp(argv[i], "older", 5) == 0 && argv[i][5]) only = atoi(argv[i] + 5); }
    }
    if (sit || (!named && (groups & 1))) fails += situations() + own_situations() + lasting_situations() + vault_situations() + card_situations();
    if (older || (!named && (groups & 1))) fails += older_situations(only);
    if (groups & 1) printf("%-32s %-15s %6s %6s | %5s %5s %5s %5s %5s %5s %5s %5s %5s\n", "", "", "writes", "runs", "1", "2", "3", "4", "5", "6", "7", "8", "S");
    for (int k = 0; k < NCASES; k++) {
        bool want = named == 0;
        for (int i = 1; i < argc; i++) want |= strcmp(argv[i], CASES[k].key) == 0;
        for (int g = 0; want && g < 6; g++) if (groups & (1 << g)) fails += run_case(&CASES[k], g);
    }
    if (T->report) return 0;
    printf("%s\n", fails ? "FAIL" : "PASS");
    return fails ? 1 : 0;
}
