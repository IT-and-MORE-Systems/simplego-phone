/**
 * SimpleGo - test_typed.c
 * Phone 38b: a typed text is stored by a task of its own, and what was
 * written before the clock was set gets its time later. In the world of the
 * power cut test (cut_world.h).
 *
 * Two tasks: the storing step (typed_step) runs at every point of the App
 * Task's work: before each write and around the outbox's lock. For each of
 * these points the power goes at every write, or the write fails. After it
 * every text that was stored is in its chat once, in its order, went to its
 * contact and to no other one, and the outbox's index and records agree.
 *
 * The clock: it is set late, twice, wrong at first, or after a restart, with
 * a cut at every write of the correction. After it no message has a time of
 * 1970, a message and its record have the same one, and it is the true one
 * where the device can know it.
 *
 * test_typed [-v] [-pI/N] [name...]    -pI/N: part I (0 to N - 1) of N of the points
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#define CUT_HARNESS
#include "cut_port.h"
#include "cut_world.h"
#include <stdarg.h>
#include "simplego_core.h"
#include "sg_files.h"
#include "sg_outfile.h"
#include "sg_stamp.h"
#include "sg_vault.h"
#include "smp_chat_local.h"
#include "smp_contacts.h"
#include "smp_outbox.h"
#include "smp_own_msg.h"
#include "smp_storage.h"
#include "smp_typed.h"

#define TEXTS 40
enum { NOT_TYPED, TYPED, STORING, STORED, REFUSED };

typedef struct {
    char id[32], text[48];
    uint8_t st, flags;
    int64_t ts;
} ln_t;

/* everything that outlives a restart */
typedef struct {
    struct { char text[48]; int slot, state; int64_t at; bool may_go; } x[TEXTS];
    int n;
    ln_t l[80];
    int nl;
    char why[240];
    bool verbose, error;
    int part, parts;
    long runs, bad;
    int64_t t[8];
    uint32_t item;
    char fid[17];
    int done;                       /* steps of a scenario that ran to their end */
} test_t;
static test_t *T;

static void bad(const char *fmt, ...)
{
    va_list a;
    va_start(a, fmt);
    if (!T->why[0]) vsnprintf(T->why, sizeof(T->why), fmt, a);
    va_end(a);
}

/* ---- the user ---- */

static void types(const char *text)
{
    int k = T->n++;
    snprintf(T->x[k].text, sizeof(T->x[0].text), "%s", text);
    T->x[k].slot = W->active;
    T->x[k].at = HE->now;
    T->x[k].may_go = false;
    T->x[k].state = user_types(text) ? TYPED : REFUSED;
}
/* the storing task's next step */
static void stores(void)
{
    int k = 0;
    while (k < T->n && T->x[k].state != TYPED) k++;
    if (k == T->n) return;
    int f = W->told_failed;
    T->x[k].state = STORING;
    typed_step(0);
    T->x[k].state = W->told_failed == f ? STORED : REFUSED;
}
static void stores_all(void) { while (T->n && T->x[T->n - 1].state == TYPED) stores(); }
static void writes(const char *text) { types(text); stores(); typed_app(W->offline); }

/* ---- the chat of a slot, all of it ---- */

static bool line_in(const history_message_t *m, void *ctx)
{
    (void)ctx;
    if (m->flags & HISTORY_FLAG_REMOVED || T->nl == 80) return true;
    ln_t *l = &T->l[T->nl++];
    snprintf(l->id, sizeof(l->id), "%s", m->msg_id);
    snprintf(l->text, sizeof(l->text), "%s", m->text);
    l->st = m->delivery_status;
    l->flags = m->flags;
    l->ts = m->timestamp;
    return true;
}
static void lines_of(int slot)
{
    history_walk_t w = { 0 };
    T->nl = 0;
    esp_err_t e;
    while ((e = smp_history_walk((uint8_t)slot, &w, 100, line_in, NULL)) == ESP_OK) {}
    if (e != ESP_ERR_NOT_FOUND) bad("the chat of %d does not open", slot);
    if (T->verbose) for (int i = 0; i < T->nl; i++) printf("      [%d] %s \"%s\" st %u ts %lld\n", slot, T->l[i].id, T->l[i].text, T->l[i].st, (long long)T->l[i].ts);
}
static int line_at(const char *text, int from)
{
    for (int i = from; i < T->nl; i++) if (strcmp(T->l[i].text, text) == 0) return i;
    return -1;
}
static bool went(int slot, const char *id)
{
    char tag[48];
    snprintf(tag, sizeof(tag), "text %s", id);
    for (int i = 0; slot == SLOT && i < W->on; i++) if (strcmp(W->o[i].tag, tag) == 0) return true;
    for (int i = 0; slot == OTHER && i < W->other_n && i < 8; i++) if (strcmp(W->other[i], id) == 0) return true;
    return false;
}

/* The records behind an index: each message it names is there, and one that
 * has its time and whose line has one has the same. (The layout: smp_outbox.c) */
static void look_index(int slot)
{
    uint8_t ix[35], r[600];
    char k[16];
    size_t n = 0;
    snprintf(k, sizeof(k), "obx_%02x", slot);
    if (smp_storage_load_blob(k, ix, sizeof(ix), &n) != ESP_OK) return;
    for (int i = 0; i < ix[1]; i++) {
        snprintf(k, sizeof(k), "obm_%02x%02x", slot, ix[3 + i]);
        if (smp_storage_load_blob(k, r, sizeof(r), &n) != ESP_OK) { bad("the index of %d names a message that is not there", slot); continue; }
        int64_t ts;
        memcpy(&ts, r + 9, sizeof(ts));
        for (int j = 0; j < T->nl; j++)
            if (strncmp(T->l[j].id, (const char *)r + 17, 17) == 0 && !sg_stamp_unset(ts) && !sg_stamp_unset(T->l[j].ts) && ts != T->l[j].ts)
                bad("a message and its line have different times (%lld s)", (long long)(ts - T->l[j].ts));
    }
}

/* every text against the chats; online: all of it had its time to go out */
static void look(bool online)
{
    for (int slot = SLOT; slot <= OTHER; slot++) {
        lines_of(slot);
        int at = -1, waits = 0;
        for (int k = 0; k < T->n; k++) {
            int i = line_at(T->x[k].text, 0);
            bool here = T->x[k].slot == slot;
            if (i >= 0 && !here) { bad("\"%s\" is in the chat of another contact", T->x[k].text); continue; }
            if (!here) continue;
            if (i < 0) {
                if (T->x[k].state == STORED && !T->x[k].may_go) bad("\"%s\" was stored and is gone", T->x[k].text);
                continue;
            }
            if (line_at(T->x[k].text, i + 1) >= 0) bad("\"%s\" is there twice", T->x[k].text);
            /* the line of a refused one is written when that is known */
            bool refused = T->x[k].state == REFUSED || (T->error && T->l[i].st == HISTORY_STATUS_FAILED);
            if (i < at && !refused) bad("\"%s\" is not in its place", T->x[k].text);
            if (!refused) at = i;
            /* after a write error "not sent" may be true */
            bool failed = T->error && T->l[i].st == HISTORY_STATUS_FAILED && !went(slot, T->l[i].id);
            if (online && T->x[k].state == STORED && !failed && (T->l[i].st == HISTORY_STATUS_PENDING || !went(slot, T->l[i].id)))
                bad("\"%s\" did not go out", T->x[k].text);
            if (T->x[k].state == REFUSED && T->l[i].st != HISTORY_STATUS_FAILED) bad("\"%s\" was refused and does not say so", T->x[k].text);
        }
        for (int i = 0; i < T->nl; i++) waits += T->l[i].st == HISTORY_STATUS_PENDING && !(T->l[i].flags & HISTORY_FLAG_INFO_REC);
        look_index(slot);
        if (waits != outbox_count(slot)) bad("%d line(s) wait, %d in the outbox", waits, outbox_count(slot));
        if (slot == OTHER) continue;
        /* what the relay has and no chat */
        for (int i = 0; i < W->on; i++) {
            if (strncmp(W->o[i].tag, "text ", 5) != 0) continue;
            int k = 0;
            while (k < T->nl && strcmp(T->l[k].id, W->o[i].tag + 5) != 0) k++;
            if (k == T->nl) bad("a text went out and is not in the chat");
        }
    }
}
/* every record is in the index, so none lies there for ever */
static void look_records(void)
{
    outbox_reset();
    own_msg_start();
    outbox_load();
    int left = 0;
    for (int slot = SLOT; slot <= OTHER; slot++) left += outbox_count(slot);
    if (left || outbox_bytes()) bad("all went out, and %d message(s), %u bytes are left", left, (unsigned)outbox_bytes());
}

/* ============================================================
 * Two tasks
 * ============================================================ */

typedef struct {
    const char *name;
    void (*prep)(void);             /* stored, before the base state */
    void (*arm)(void);              /* after the start, in the RAM */
    void (*app)(void);              /* the App Task's work */
    void (*second)(void);
    void (*after)(void);            /* once the power is back, or without a cut */
} scene_t;

static void second_contact(void)
{
    contacts_db.contacts[OTHER].active = 1;
    contacts_db.num_contacts = 2;
    snprintf(contacts_db.contacts[OTHER].name, 32, "Second");
    save_contacts_to_nvs();
    smp_history_contact_created(OTHER);
    smp_history_process_pending();
}
static void p_two(void) { second_contact(); writes("before"); app_settle(); }
static void p_waits(void)
{
    second_contact();
    W->offline = true;
    writes("waits 1");
    writes("waits 2");
    W->offline = false;
}
static void none(void) {}

static void a_ab(void) { types("A"); stores(); types("B"); }
static void a_b(void) { types("B"); }
static void op_turns(void) { app_turn(); app_turn(); }

/* the chat is changed right after typing */
static void a_change(void)
{
    types("A");
    stores();
    types("B");
    W->active = OTHER;
    types("C, for the second");
    W->active = SLOT;
}
static void op_change(void) { W->active = OTHER; app_turn(); W->active = SLOT; app_turn(); }

/* four at once, as fast as the queue takes them */
static void a_many(void) { types("A"); types("B"); types("C"); types("D"); stores(); }

static void op_clear(void)
{
    for (int k = 0; k < T->n; k++) T->x[k].may_go = true;       /* typed before the clearing: with it or not */
    smp_request_clear_history(SLOT);
    app_turn();
}
static void z_more(void) { types("typed later"); stores(); }

/* the contact is deleted; the slot gets the next one at once */
static void op_delete(void)
{
    for (int k = 0; k < T->n; k++) T->x[k].may_go = true;
    contact_delete_later(OTHER);
    save_contacts_to_nvs();
    contact_delete_pending();
    T->done = 1;
}
static void a_delete(void) { W->active = OTHER; types("A, for who goes"); stores(); types("B, for who goes"); types("C, stored when the next one is there"); W->active = SLOT; }
static void z_next(void)
{
    /* what is typed for the one who is gone must not be in the next one's chat */
    if (!contacts_db.contacts[OTHER].active && !contact_slot_dying(OTHER)) {
        second_contact();
        for (int k = 0; k < T->n; k++) if (T->x[k].slot == OTHER) T->x[k].slot = -1;
        stores_all();
        W->active = OTHER;
        types("for the next one");
        stores();
        W->active = SLOT;
    }
}

/* a lock at this point: nothing goes out any more, the App Task ends */
static void s_lock(void)
{
    HE->stopping = true;
    W->relay_up = false;
    types("C, right before the lock");
}
static void op_lock(void)
{
    app_turn();
    int f = W->told_failed;
    for (int k = 0; k < T->n; k++) if (T->x[k].state == TYPED) T->x[k].state = STORING;
    typed_stop();                   /* it stores what was typed */
    for (int k = 0; k < T->n; k++) {
        if (T->x[k].state != STORING) continue;
        T->x[k].state = STORED;
        T->x[k].may_go = W->told_failed != f;       /* a write error: one of them was refused, and it was said */
    }
    if (!typed_free()) bad("the storing task still runs");
    if (user_types("typed after the lock")) bad("a text is taken after the lock");
    outbox_reset();
}

/* the outbox is full: 31 wait */
static void p_full(void)
{
    second_contact();
    W->offline = true;
    for (int i = 0; i < OUTBOX_MAX - 1; i++) {
        char t[24];
        snprintf(t, sizeof(t), "waits %d", i);
        writes(t);
    }
    W->offline = false;
}
static void a_full(void) { W->offline = true; types("the last one"); types("too many"); types("too many 2"); stores(); }
static void s_both(void) { stores(); stores(); }
static void z_full(void)
{
    if (T->x[OUTBOX_MAX].state == STORED || T->x[OUTBOX_MAX + 1].state == STORED) bad("more than the outbox holds was taken");
}

static const scene_t SCENES[] = {
    { "a text is stored while one is sent",        p_two,   a_ab,     op_turns,  stores, none },
    { "a text is stored while two go out",         p_waits, a_b,      op_turns,  stores, none },
    { "many texts",                                p_two,   a_many,   op_turns,  s_both, none },
    { "the chat is changed after typing",          p_two,   a_change, op_change, s_both, none },
    { "the chat is cleared",                       p_waits, a_b,      op_clear,  stores, z_more },
    { "the contact is deleted",                    p_two,   a_delete, op_delete, stores, z_next },
    { "a lock",                                    p_two,   a_ab,     op_lock,   s_lock, none },
    { "the outbox is full",                        p_full,  a_full,   op_turns,  s_both, z_full },
};

static int s_scene_n;                   /* texts of prep */
static test_t *T0;

/* mode at write at (-1: none), the other task at point p */
static void scene_run(const scene_t *s, long p, cut_mode_t mode, long at)
{
    world_rollback();
    HE->refused = 0;
    long runs = T->runs, bads = T->bad;
    *T = *T0;
    T->runs = runs + 1;
    T->bad = bads;
    T->error = at >= 0 && (mode == CUT_ERR_ONE || mode == CUT_ERR_ALL || mode == CUT_ERR_SAME);
    world_boot();
    s->arm();
    HE->pt = 0;
    HE->pt_at = p;
    HE->second = s->second;
    HE->steps = 0;
    HE->mode = at < 0 ? CUT_NONE : mode;
    HE->at = at;
    HE->armed = true;
    bool cut = true;
    if (__builtin_setjmp(HE->jb) == 0) {
        s->app();
        if (HE->second) { HE->second = NULL; HE->in_second = true; s->second(); HE->in_second = false; }
        cut = false;
    }
    HE->armed = false;
    HE->mode = CUT_NONE;
    HE->second = NULL;
    if (T->verbose) printf("   -- point %ld, %s at write %ld%s\n", p, mode == CUT_WHOLE ? "cut after" : mode == CUT_HALF ? "cut in" : "error", at, cut ? "" : " (goes on)");
    bool goes_on = !cut && !HE->stopping;
    HE->stopping = false;
    if (!goes_on) HE->refused = 0;              /* after a restart the card takes it again */
    W->relay_up = true;
    W->offline = false;
    W->active = SLOT;
    if (cut) {
        /* a message is written before the index names it (clearing takes the
         * messages first: it is done again as a whole) */
        T->nl = 0;
        if (!T->x[T->n - 1].may_go) { look_index(SLOT); look_index(OTHER); }
    }
    if (!goes_on) {
        /* what was only typed is gone with the RAM; the order of what was
         * being stored is the user's */
        for (int k = 0; k < T->n; k++) if (T->x[k].state == TYPED) T->x[k].state = REFUSED;
        world_boot();
        look(false);
    }
    if (mode == CUT_ERR_SAME && goes_on)
        for (int i = 0; i < 8; i++) { app_turn(); HE->now += 70; }
    HE->refused = 0;
    app_turn();
    s->after();
    for (int i = 0; i < 12; i++) { app_turn(); HE->now += 70; }
    app_settle();
    look(true);
    world_boot();
    app_settle();
    look(true);
    look_records();
}

static int scene(const scene_t *s)
{
    world_new();
    memset(T->x, 0, sizeof(T->x));
    T->n = 0;
    T->runs = T->bad = 0;
    s->prep();
    s_scene_n = T->n;
    world_base();
    *T0 = *T;
    /* without a cut and without the other task: how many points, how many writes */
    scene_run(s, 1000000, CUT_NONE, -1);
    world_rollback();
    world_boot();
    s->arm();
    HE->pt = 0; HE->pt_at = 1000000; HE->second = none; HE->steps = 0; HE->armed = false; HE->mode = CUT_NONE;
    s->app();
    long points = HE->pt, writes_n = HE->steps + 6;
    static const cut_mode_t MODE[] = { CUT_WHOLE, CUT_HALF, CUT_ERR_ONE, CUT_ERR_ALL, CUT_ERR_SAME };
    char first[320] = "";
    for (long p = T->part; p <= points; p += T->parts) {
        for (long at = -1; at < writes_n; at++) {
            for (int m = 0; m < (at < 0 ? 1 : 5); m++) {
                T->why[0] = '\0';
                scene_run(s, p, MODE[m], at);
                if (!T->why[0]) continue;
                T->bad++;
                if (!first[0]) snprintf(first, sizeof(first), "point %ld, write %ld, mode %d: %s", p, at, MODE[m], T->why);
            }
        }
    }
    printf("%-44s %4ld points %3ld writes %7ld runs %6ld bad\n", s->name, points, writes_n - 6, T->runs, T->bad);
    if (first[0]) printf("     FAIL: %s\n", first);
    fflush(stdout);
    return T->bad ? 1 : 0;
}

/* ============================================================
 * The clock
 * ============================================================ */

static void say(const char *what, int *fails)
{
    printf("%-70s %s%s\n", what, T->why[0] ? "FAIL: " : "ok", T->why);
    if (T->why[0]) (*fails)++;
    T->why[0] = '\0';
    fflush(stdout);
}

/* the lines' times. exact: as they were typed; else between typing and now */
static void times(bool exact)
{
    lines_of(SLOT);
    look_index(SLOT);
    for (int k = 0; k < T->n; k++) {
        int i = line_at(T->x[k].text, 0);
        if (T->x[k].slot != SLOT || T->x[k].state != STORED) continue;
        if (i < 0) { bad("\"%s\" is gone", T->x[k].text); continue; }
        if (line_at(T->x[k].text, i + 1) >= 0) bad("\"%s\" is there twice", T->x[k].text);
        int64_t d = T->l[i].ts - T->x[k].at;
        if (sg_stamp_unset(T->l[i].ts)) bad("\"%s\" still has no time", T->x[k].text);
        else if (d < -2 || T->l[i].ts > HE->now + 2) bad("\"%s\" has a time it cannot have (%lld s off)", T->x[k].text, (long long)d);
        else if (T->t[6] && k && T->l[i].ts < T->t[6] - 2) bad("\"%s\" is of an earlier start and has a time before the clock was set", T->x[k].text);
        else if (exact && d > 2) bad("\"%s\" is %lld s late", T->x[k].text, (long long)d);
    }
}
/* the clock is set, a cut at every write of what follows. early: texts typed
 * in an earlier start, whose clock was never set */
static void clock_case(const char *what, bool early, bool offline, int *fails)
{
    world_new();
    memset(T->x, 0, sizeof(T->x));
    T->n = 0;
    writes("with a clock");
    app_settle();
    HE->unset = true;
    world_boot();
    HE->now += 20;
    writes("sent without a clock");
    app_settle();
    HE->now += 30;
    W->offline = true;
    writes("waits 1");
    HE->now += 5;
    writes("waits 2");
    app_turn();
    T->t[7] = HE->starts;
    world_base();
    *T0 = *T;
    long n = 0, bads = 0;
    char first[300] = "";
    for (int two = 0; two < 2; two++) {
        for (long at = -1; at < 80; at++) {
            for (int m = 0; m < 5; m++) {
                static const cut_mode_t MODE[] = { CUT_WHOLE, CUT_HALF, CUT_ERR_ONE, CUT_ERR_ALL, CUT_ERR_SAME };
                world_rollback();
                *T = *T0;
                T->error = MODE[m] == CUT_ERR_ONE || MODE[m] == CUT_ERR_ALL || MODE[m] == CUT_ERR_SAME;
                HE->unset = true;
                /* without `early` the RAM goes too, but it is the same start
                 * of the chip, as after a lock */
                int64_t begin = HE->now - 5;
                HE->now += early ? 700 : 100;
                if (!early) {
                    HE->starts = (uint32_t)T->t[7] - 1;
                    world_boot();
                    HE->booted = begin;
                } else {
                    world_boot();
                }
                W->offline = offline;
                app_turn();
                HE->now += 40;
                HE->unset = false;
                T->t[6] = early ? HE->now : 0;
                HE->steps = 0;
                HE->mode = at < 0 ? CUT_NONE : MODE[m];
                HE->at = at;
                HE->armed = true;
                bool cut = true;
                if (__builtin_setjmp(HE->jb) == 0) {
                    app_turn();
                    HE->now += 5;
                    if (two) HE->wrong = 90;    /* set again, by a better source */
                    app_turn();
                    app_turn();
                    cut = false;
                }
                bool all = HE->steps <= at;
                HE->armed = false;
                HE->mode = CUT_NONE;
                HE->wrong = 0;
                if (!cut) for (int i = 0; i < 8; i++) { app_turn(); HE->now += 35; }
                HE->refused = 0;
                T->why[0] = '\0';
                if (cut) world_boot();
                for (int i = 0; i < 4; i++) { app_turn(); HE->now += 35; }
                times(at < 0 && !early);
                W->offline = false;
                for (int i = 0; i < 4; i++) { app_turn(); HE->now += 65; }
                app_settle();
                times(at < 0 && !early);
                look(true);
                world_boot();
                app_settle();
                times(at < 0 && !early);
                look(true);
                if (env_has("own_clk")) bad("the list of lines without a time is left");
                n++;
                if (T->why[0]) {
                    bads++;
                    if (!first[0]) snprintf(first, sizeof(first), "write %ld, mode %d%s: %s", at, m, two ? ", set twice" : "", T->why);
                }
                if (at < 0) break;
                if (all && m == 4) at = 80;
            }
        }
    }
    T->why[0] = '\0';
    if (first[0]) bad("%s (%ld of %ld runs)", first, bads, n);
    char t[120];
    snprintf(t, sizeof(t), "%s (%ld runs)", what, n);
    say(t, fails);
    HE->unset = false;
}

/* a text is typed before the App Task runs: the storing task is the first
 * who needs the outbox */
static void early_case(int *fails)
{
    world_new();
    memset(T->x, 0, sizeof(T->x));
    T->n = 0;
    W->offline = true;
    writes("waits 1");
    writes("waits 2");
    outbox_reset();
    own_msg_start();
    types("typed early");
    stores();
    if (outbox_count(SLOT) != 3 || outbox_bytes() != 7 + 7 + 11) bad("%d wait, %u bytes", outbox_count(SLOT), (unsigned)outbox_bytes());
    own_msg_lines();
    W->offline = false;
    app_settle();
    look(true);
    look_records();
    say("a text is typed before the App Task runs", fails);
}

static int clock_all(void)
{
    int fails = 0;
    early_case(&fails);
    clock_case("the clock is set late, no relay", false, true, &fails);
    clock_case("the clock is set late, the relay is there", false, false, &fails);
    clock_case("the clock is set after a restart, no relay", true, true, &fails);
    clock_case("the clock is set after a restart, the relay is there", true, false, &fails);

    /* the clock was a day ahead when it was set, then right: a message that
     * waits is "from tomorrow", a younger one is older than that */
    world_new();
    memset(T->x, 0, sizeof(T->x));
    T->n = 0;
    writes("with a clock");
    app_settle();
    HE->unset = true;
    world_boot();
    HE->now += 20;
    W->offline = true;
    writes("waits");
    HE->unset = false;
    HE->wrong = 86400;
    app_turn();
    HE->wrong = 0;
    HE->now += 10;
    writes("younger");
    app_turn();
    HE->now += 100;
    world_boot();
    app_turn();
    lines_of(SLOT);
    if (line_at("waits", line_at("waits", 0) + 1) >= 0) bad("the look ended early: \"waits\" is there twice");
    W->offline = false;
    app_settle();
    look(true);
    say("a corrected time does not end the look for a line too early", &fails);

    /* the chat list and the opened chat while there is no clock */
    world_new();
    memset(T->x, 0, sizeof(T->x));
    T->n = 0;
    HE->unset = true;
    world_boot();
    HE->now += 30;
    writes("first ever");
    app_settle();
    sg_chat_summary_t s;
    if (!sg_chat_summary(SLOT, &s) || s.timestamp != 0) bad("the chat list has a date: %lld", (long long)s.timestamp);
    history_message_t *b = cut_calloc(HISTORY_MAX_LOAD, sizeof(*b));
    int n = 0;
    smp_history_load_recent(SLOT, b, HISTORY_MAX_LOAD, &n);
    own_msg_check(SLOT, b, n);
    if (n != 1 || b[0].timestamp != 0) bad("the opened chat has a date: %lld", n ? (long long)b[0].timestamp : -1);
    if (n == 1 && sg_msg_can_edit(&b[0], HE->now)) bad("a message without a time can be edited");
    HE->unset = false;
    app_turn();
    smp_history_load_recent(SLOT, b, HISTORY_MAX_LOAD, &n);
    own_msg_check(SLOT, b, n);
    if (n != 1 || !sg_msg_can_edit(&b[0], HE->now) || !sg_msg_can_delete_for_all(&b[0], HE->now)) bad("it cannot be edited and deleted after the clock was set");
    if (!sg_chat_summary(SLOT, &s) || s.timestamp < HE->now - 5) bad("the chat list has no time");
    cut_free(b);
    say("no date without a clock, then edit and delete work", &fails);

    /* a line that no list knows: an older firmware wrote it */
    world_new();
    memset(T->x, 0, sizeof(T->x));
    T->n = 0;
    b = cut_calloc(1, sizeof(*b));
    b->direction = HISTORY_DIR_SENT;
    b->delivery_status = HISTORY_STATUS_SENT;
    b->timestamp = 47;
    snprintf(b->msg_id, sizeof(b->msg_id), "b2xkZXIgZmlybXdh");
    b->text_len = (uint16_t)snprintf(b->text, sizeof(b->text), "of 1970");
    smp_history_append(SLOT, b);
    cut_free(b);
    world_boot();
    user_reads();
    lines_of(SLOT);
    if (T->nl != 1 || T->l[0].ts < HE->now - 5) bad("it is still of 1970");
    say("a line of an older firmware gets a time when its chat opens", &fails);

    /* more lines without a time than the list holds */
    world_new();
    memset(T->x, 0, sizeof(T->x));
    T->n = 0;
    HE->unset = true;
    world_boot();
    for (int i = 0; i < 52; i++) {
        char t[24];
        snprintf(t, sizeof(t), "n%d", i);
        user_text(t);
        W->on = 0;
        W->mem_n = 0;
    }
    HE->unset = false;
    app_turn();
    lines_of(SLOT);
    int un = 0;
    for (int i = 0; i < T->nl; i++) un += sg_stamp_unset(T->l[i].ts);
    if (un != 4) bad("%d of 52 have no time, 4 were expected", un);
    if (outbox_count(SLOT)) bad("something still waits");
    say("a full list drops the oldest", &fails);
    HE->unset = false;
    return fails;
}

/* ---- files, notes ---- */

static int files_all(void)
{
    int fails = 0;
    long n = 0, bads = 0;
    char first[300] = "";
    world_new();
    memset(T->x, 0, sizeof(T->x));
    T->n = 0;
    HE->unset = true;
    world_boot();
    HE->now += 50;
    uint32_t id = 0;
    file_msg("f1", "a file.txt");
    relay_pump();
    static sg_files_node_t have[4];
    if (download("f1", 1) != 0 || sg_files_recent(have, 4) != 1) { printf("no file\n"); exit(3); }
    T->item = have[0].id;
    sg_vault_write(&id, "A note", "its text");
    W->offline = true;
    T->t[0] = HE->now;
    T->t[7] = HE->starts;
    if (!user_file(T->item, T->fid)) { printf("the file is not queued\n"); exit(3); }
    app_turn();
    world_base();
    *T0 = *T;
    for (int early = 0; early < 2; early++) {
        for (long at = -1; at < 80; at++) {
            for (int m = 0; m < 5; m++) {
                static const cut_mode_t MODE[] = { CUT_WHOLE, CUT_HALF, CUT_ERR_ONE, CUT_ERR_ALL, CUT_ERR_SAME };
                world_rollback();
                *T = *T0;
                HE->unset = true;
                HE->now += 200;
                if (!early) {
                    HE->starts = (uint32_t)T->t[7] - 1;
                    world_boot();
                    HE->booted = T->t[0] - 55;
                } else {
                    world_boot();
                }
                W->offline = true;
                app_turn();
                HE->now += 40;
                HE->unset = false;
                HE->steps = 0;
                HE->mode = at < 0 ? CUT_NONE : MODE[m];
                HE->at = at;
                HE->armed = true;
                bool cut = true;
                if (__builtin_setjmp(HE->jb) == 0) { app_turn(); HE->now += 5; app_turn(); cut = false; }
                bool all = HE->steps <= at;
                HE->armed = false;
                HE->mode = CUT_NONE;
                if (!cut) for (int i = 0; i < 8; i++) { app_turn(); HE->now += 35; }
                HE->refused = 0;
                T->why[0] = '\0';
                if (cut) world_boot();
                app_turn();
                HE->now += 35;
                app_turn();
                for (int round = 0; round < 2; round++) {
                    lines_of(SLOT);
                    int k = 0;
                    while (k < T->nl && strcmp(T->l[k].id, T->fid) != 0) k++;
                    if (k == T->nl) bad("the file's line is gone");
                    else if (sg_stamp_unset(T->l[k].ts)) bad("the file's line has no time");
                    else if (T->l[k].ts < T->t[0] - 2 || T->l[k].ts > HE->now) bad("the file's line has a wrong time");
                    else if (at < 0 && !early && T->l[k].ts > T->t[0] + 2) bad("the file's line is %lld s late", (long long)(T->l[k].ts - T->t[0]));
                    else T->t[1 + round] = T->l[k].ts;
                    W->offline = false;
                    for (int i = 0; i < 4; i++) { app_turn(); HE->now += 65; }
                }
                if (!T->why[0] && T->t[1] != T->t[2]) bad("the file's line changed its time");
                static sg_files_node_t f[16];
                int nf = sg_files_recent(f, 16);
                if (nf != 2) bad("%d items in the Vault, not 2", nf);
                /* a write error of the index: with the next start */
                if (at >= 0) { world_boot(); app_turn(); nf = sg_files_recent(f, 16); }
                for (int i = 0; i < nf; i++) if (sg_stamp_unset(f[i].added)) bad("an item of the Vault has no time");
                int64_t ed = 0;
                if (sg_vault_read(id, NULL, 0, NULL, 0, &ed) != 0 || sg_stamp_unset(ed)) bad("the note has no time");
                if (sg_outfile_count(-1)) bad("the file still waits");
                n++;
                if (T->why[0]) {
                    bads++;
                    if (!first[0]) snprintf(first, sizeof(first), "write %ld, mode %d%s: %s", at, m, early ? ", after a restart" : "", T->why);
                }
                if (at < 0) break;
                if (all && m == 4) at = 80;
            }
        }
    }
    T->why[0] = '\0';
    if (first[0]) bad("%s (%ld of %ld runs)", first, bads, n);
    char t[100];
    snprintf(t, sizeof(t), "a queued file, the Vault's items and a note (%ld runs)", n);
    say(t, &fails);
    HE->unset = false;
    return fails;
}

int main(int argc, char **argv)
{
    env_init();
    T = calloc(1, sizeof(*T));
    T0 = calloc(1, sizeof(*T0));
    T->parts = 1;
    const char *names[8];
    int nn = 0, fails = 0;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-v") == 0) T->verbose = HE->verbose = true;
        else if (strncmp(argv[i], "-p", 2) == 0) sscanf(argv[i] + 2, "%d/%d", &T->part, &T->parts);
        else if (nn < 8) names[nn++] = argv[i];
    }
    for (size_t i = 0; i < sizeof(SCENES) / sizeof(SCENES[0]); i++) {
        bool want = nn == 0;
        for (int k = 0; k < nn; k++) want |= strstr(SCENES[i].name, names[k]) != NULL;
        if (want) fails += scene(&SCENES[i]);
    }
    bool c = nn == 0, f = nn == 0;
    for (int k = 0; k < nn; k++) { c |= strcmp(names[k], "clock") == 0; f |= strcmp(names[k], "files") == 0; }
    if (c) fails += clock_all();
    if (f) fails += files_all();
    printf("%s\n", fails ? "FAIL" : "PASS");
    return fails ? 1 : 0;
}
