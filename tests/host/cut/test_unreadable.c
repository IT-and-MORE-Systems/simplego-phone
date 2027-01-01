/**
 * SimpleGo - test_unreadable.c
 * Phone 38, addendum 1: what cannot be read is not empty. The device's own
 * smp_storage.c on an NVS that does not answer once, or not in this start,
 * has no memory, or drops an entry whose checksum is wrong (as ESP-IDF 6.1.1
 * does), and above it what asks it at a start: the contact list, the
 * transport mode, the home relay, the server list, the disappearing
 * messages, the chats' key. What was stored has to be there again at the
 * next good start, and meanwhile nothing may act as if there were nothing.
 *
 * The key store has a test of its own (../test_profile.c); messages, notes
 * and files with every record unreadable: test_power_cut -g16.
 *
 * test_unreadable [-v]
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#define CUT_HARNESS
#include "cut_port.h"
#include "cut_world.h"
#include "simplego_core.h"
#include "smp_contacts.h"
#include "smp_home_relay.h"
#include "smp_servers.h"
#include "smp_storage.h"
#include "smp_timed.h"
#include "sg_app_store.h"
#include "sg_app_store_int.h"
#include "sodium.h"
#include "sg_transport_mode.h"
#include "nvs.h"

/* on the host's heap: a restart puts every static back */
typedef struct { int ok, failed; contact_t c[4]; } count_t;
static count_t *T;
#define CHECK(c, ...) do { bool r_ = (c); if (r_) T->ok++; else T->failed++; \
    printf(r_ ? "ok   " : "FAIL "); printf(__VA_ARGS__); printf("\n"); } while (0)

typedef enum { F_ONCE, F_ALWAYS, F_NOMEM, F_ALL, F_GONE, FAULTS } fault_t;
static const char *const FAULT[] = { "one read fails", "it does not answer in this start", "no memory for it",
                                     "the NVS does not answer in this start", "NVS dropped it" };
static void fault(fault_t f, const char *key)
{
    if (f == F_GONE) env_damage(key);
    else env_unread(f == F_ONCE ? RD_ONCE : f == F_NOMEM ? RD_NOMEM : RD_ALWAYS, key, f == F_ALL);
}
static void good(void) { env_unread(RD_GOOD, NULL, false); }
/* a restart; what does not answer stays so */
static void start(void)
{
    env_boot();
    smp_storage_init();
}

/* ---- the records themselves ---- */

static void records(void)
{
    world_new();
    uint8_t b[64], v[40];
    size_t n = 0;
    memset(v, 0x31, sizeof(v));
    smp_storage_save_blob("user_name", v, sizeof(v));
    smp_storage_save_blob("tz_offset", v, 1);
    static const char *const K[] = { "user_name", "tz_offset" };
    for (int k = 0; k < 2; k++) {
        size_t len = k ? 1 : sizeof(v);
        const char *what = k ? "a device key" : "a sealed record";
        start();
        fault(F_ONCE, K[k]);
        CHECK(smp_storage_load_blob(K[k], b, sizeof(b), &n) == ESP_OK && n == len && memcmp(b, v, len) == 0, "%s, one read fails: it is read again", what);
        for (int f = F_ALWAYS; f <= F_NOMEM; f++) {
            good();
            start();
            fault(f, K[k]);
            esp_err_t e = smp_storage_load_blob(K[k], b, sizeof(b), &n);
            bool there = smp_storage_exists(K[k]);
            good();
            esp_err_t s = smp_storage_save_blob(K[k], "x", 1), y = smp_storage_save_blob_sync(K[k], "x", 1);
            CHECK(e != ESP_OK && e != ESP_ERR_NVS_NOT_FOUND && there && !smp_storage_gone(K[k]) && s != ESP_OK && y != ESP_OK,
                  "%s, %s: an error, never \"not found\", and it is not replaced", what, FAULT[f]);
            CHECK(smp_storage_load_blob(K[k], b, sizeof(b), &n) == ESP_OK && memcmp(b, v, len) == 0 &&
                      smp_storage_save_blob(K[k], v, len) == ESP_OK, "%s: it answers again: read, and from then on it can be saved", what);
        }
        start();
        fault(F_ALWAYS, K[k]);
        smp_storage_load_blob(K[k], b, sizeof(b), &n);
        good();
        smp_storage_replace(K[k]);
        CHECK(smp_storage_save_blob(K[k], v, len) == ESP_OK, "%s: a value the user chose just now replaces it", what);
        start();
        fault(F_GONE, K[k]);
        esp_err_t e1 = smp_storage_load_blob(K[k], b, sizeof(b), &n), e2 = smp_storage_load_blob(K[k], b, sizeof(b), &n);
        CHECK(e1 == ESP_ERR_INVALID_CRC && e2 == ESP_ERR_INVALID_CRC && smp_storage_gone(K[k]) && smp_storage_exists(K[k]),
              "%s, dropped by NVS: an error in this run, not \"not found\"", what);
        start();
        CHECK(smp_storage_load_blob(K[k], b, sizeof(b), &n) == ESP_ERR_NVS_NOT_FOUND && !smp_storage_exists(K[k]) &&
                  smp_storage_save_blob(K[k], v, len) == ESP_OK, "%s: from the next start on it is not there", what);
    }
    start();
    CHECK(smp_storage_load_blob("nothing", b, sizeof(b), &n) == ESP_ERR_NVS_NOT_FOUND && !smp_storage_exists("nothing"), "a record that never was: not found");
    fault(F_ALL, "");
    CHECK(smp_storage_load_blob("nothing", b, sizeof(b), &n) != ESP_ERR_NVS_NOT_FOUND && smp_storage_exists("nothing") && smp_storage_rec_count() == -1,
          "nothing answers: nobody says that there is nothing");
    good();
    CHECK(smp_storage_rec_count() == 1, "and then the records are there");

    /* two copies */
    smp_storage_save_pair("pair", v, sizeof(v));
    static const char *const P[] = { "pair", "pair2" };
    for (int k = 0; k < 2; k++) {
        for (int f = 0; f < FAULTS; f++) {
            if (f == F_ALL) continue;
            start();
            fault(f, P[k]);
            memset(b, 0, sizeof(b));
            bool r = smp_storage_load_pair("pair", b, sizeof(b), &n) == ESP_OK && n == sizeof(v) && memcmp(b, v, sizeof(v)) == 0;
            good();
            start();
            r = r && smp_storage_load_blob(P[k], b, sizeof(b), &n) == ESP_OK && memcmp(b, v, sizeof(v)) == 0;
            CHECK(r, "stored twice, copy %d, %s: the value, and both are there again", k + 1, FAULT[f]);
        }
    }
    v[0] = 0x32;
    smp_storage_save_blob("pair", v, sizeof(v));
    start();
    CHECK(smp_storage_load_pair("pair", b, sizeof(b), &n) == ESP_OK && b[0] == 0x32 &&
              smp_storage_load_blob("pair2", b, sizeof(b), &n) == ESP_OK && b[0] == 0x32, "an older firmware changed the first one: it counts, the second follows");
}

/* ---- the contact list ---- */

static const int AT[4] = { SLOT, 7, 40, 127 };
static void contact_make(int slot, int i)
{
    contact_t *c = &contacts_db.contacts[slot];
    memset(c, 0, sizeof(*c));
    snprintf(c->name, sizeof(c->name), "Contact %d", i);
    memset(c->rcv_auth_secret, 0x40 + i, sizeof(c->rcv_auth_secret));
    c->recipient_id_len = 24;
    c->active = 1;
    contacts_db.num_contacts++;
    char k[16];
    snprintf(k, sizeof(k), "peer_%02x", slot);
    smp_storage_save_blob(k, c, 64);
}
static void list_start(void)
{
    start();
    contacts_db = (contacts_db_t){ 0 };
    contacts_init_psram();
    load_contacts_from_nvs();
}
static void four_contacts(void)
{
    world_new();
    for (int i = 0; i < 4; i++) contact_make(AT[i], i);
    save_contacts_to_nvs();
    for (int i = 0; i < 4; i++) T->c[i] = contacts_db.contacts[AT[i]];
    list_start();
    world_base();
}
/* every contact with its whole record */
static bool all_there(void)
{
    if (contacts_unreadable()) return false;
    for (int i = 0; i < 4; i++) if (memcmp(&contacts_db.contacts[AT[i]], &T->c[i], sizeof(contact_t)) != 0) return false;
    return contacts_db.num_contacts == 4;
}

static void contacts(void)
{
    four_contacts();
    CHECK(all_there() && sg_contact_count() == 4 && env_has("cnt_map"), "four contacts, and the map of their slots");
    int lost = 0, unseen = 0, given = 0, runs = 0;
    for (int i = 0; i < 4; i++) {
        char k[16];
        snprintf(k, sizeof(k), "cnt_%02x", AT[i]);
        for (int f = 0; f < F_GONE; f++) {
            world_rollback();
            fault(f, k);
            list_start();
            runs++;
            /* nothing answers at all: no list, the device says so */
            unseen += f == F_ALL ? !contacts_store_down() : contacts_store_down() || sg_contact_count() != 4 || !sg_contact_is_active(AT[i]);
            given += contact_slot_free(AT[i]);
            /* what a run does with the list */
            save_contacts_to_nvs();
            save_contact_single(AT[i]);
            contact_delete_load();
            contact_delete_pending();
            good();
            save_contacts_to_nvs();
            list_start();
            lost += !all_there();
        }
    }
    CHECK(!lost && !unseen && !given, "each contact unreadable in every way, the list stored meanwhile (%d starts): %d lost, %d not in the list, %d slots given away",
          runs, lost, unseen, given);
    world_rollback();
    fault(F_GONE, "cnt_28");
    list_start();
    bool first = sg_contact_count() == 4 && contact_unreadable(0x28) && !contact_slot_free(0x28);
    save_contacts_to_nvs();
    list_start();
    CHECK(first && sg_contact_count() == 4 && contact_unreadable(0x28) && !contact_slot_free(0x28) && contacts_db.num_contacts == 3,
          "NVS dropped a contact: it stays in the list as unreadable, also at the next start");
    contact_delete_later(0x28);
    save_contacts_to_nvs();
    contact_delete_pending();
    CHECK(sg_contact_count() == 3 && contact_slot_free(0x28) && !env_has("peer_28"), "the user deletes it: it goes with all it left");
    list_start();
    CHECK(sg_contact_count() == 3 && contact_slot_free(0x28), "for good");
    world_rollback();
    env_unread(RD_ALWAYS, "cnt_28", false);
    list_start();
    contact_delete_later(0x28);
    save_contacts_to_nvs();
    contact_delete_pending();
    good();
    list_start();
    CHECK(sg_contact_count() == 3 && !env_has("cnt_28") && !env_has("peer_28"), "the same with one that only does not answer");
    /* an older firmware: no map, or a map it does not know */
    world_rollback();
    smp_storage_delete("cnt_map");
    list_start();
    CHECK(all_there() && env_has("cnt_map"), "no map yet (a device of today): the same list, and the map is there");
    world_rollback();
    smp_storage_delete("cnt_07");
    smp_storage_delete("peer_07");
    list_start();
    CHECK(sg_contact_count() == 3 && contact_slot_free(7), "a contact an older firmware deleted: gone, not unreadable");
    for (int f = F_ALWAYS; f < FAULTS; f++) {
        if (f == F_ALL) continue;
        world_rollback();
        fault(f, "cnt_map");
        list_start();
        save_contacts_to_nvs();
        good();
        list_start();
        CHECK(all_there(), "the map: %s: the list is whole", FAULT[f]);
    }
    /* a new contact and a deletion, cut at every write */
    int bad = 0, cuts = 0;
    for (int op = 0; op < 2; op++) {
        for (long at = 0; at < 200; at++) {
            world_rollback();
            list_start();
            HE->steps = 0; HE->mode = at & 1 ? CUT_HALF : CUT_WHOLE; HE->at = at / 2; HE->armed = true;
            volatile bool over = false;
            if (__builtin_setjmp(HE->jb) == 0) {
                if (op == 0) { contact_make(60, 9); save_contacts_to_nvs(); }
                else { contact_delete_later(7); save_contacts_to_nvs(); contact_delete_pending(); }
                over = true;
            }
            HE->armed = false; HE->mode = CUT_NONE;
            if (over) break;
            cuts++;
            list_start();
            contact_delete_load();
            contact_delete_pending();
            save_contacts_to_nvs();
            int n = sg_contact_count();
            bad += contacts_unreadable() != 0 || (op == 0 ? n != 4 && n != 5 : n != 3 && n != 4);
            list_start();
            bad += contacts_unreadable() != 0 || sg_contact_count() != n;
        }
    }
    CHECK(!bad && cuts > 20, "a contact added, one deleted, the power cut in %d places: before or after, none unreadable", cuts);
}

/* ---- the transport mode ---- */

static void mode(void)
{
    static const char *const K[] = { "tr_mode", "tr_mode2" };
    sg_transport_mode_t m;
    int direct = 0, other = 0, runs = 0;
    for (int want = 0; want < 2; want++) {
        for (int k = 0; k < 3; k++) {
            for (int f = 0; f < FAULTS; f++) {
                world_new();
                sg_transport_mode_save((sg_transport_mode_t)want);
                start();
                if (k < 2) fault(f, K[k]);
                else if (f == F_GONE) { env_damage(K[0]); env_damage(K[1]); }
                else fault(F_ALL, "");
                bool known = sg_transport_mode_load(&m);
                runs++;
                if (want == SG_TRANSPORT_TOR_STRICT) direct += m == SG_TRANSPORT_DIRECT;
                else direct += !known && m == SG_TRANSPORT_DIRECT;
                good();
                bool both = k == 2 && f == F_GONE;
                start();
                known = sg_transport_mode_load(&m);
                other += both ? known || m != SG_TRANSPORT_TOR_STRICT : !known || m != (sg_transport_mode_t)want;
            }
        }
    }
    CHECK(!direct && !other, "the mode, one copy or both unreadable or dropped (%d starts): %d times a direct connection nobody chose, "
          "%d times another mode afterwards", runs, direct, other);
    CHECK(sg_transport_mode_save(SG_TRANSPORT_DIRECT) && sg_transport_mode_load(&m) && m == SG_TRANSPORT_DIRECT, "both gone: Tor only, until the user chooses again");
    world_new();
    uint8_t v = 7;
    smp_storage_save_pair("tr_mode", &v, 1);
    CHECK(!sg_transport_mode_load(&m) && m == SG_TRANSPORT_TOR_STRICT, "a value that is no mode: Tor only");
    world_new();
    W->old_device = true;
    CHECK(sg_transport_mode_load(&m) && m == SG_TRANSPORT_DIRECT && !env_has("tr_mode"), "a device of today that never chose one: direct");
    CHECK(sg_transport_mode_settle() && env_has("tr_mode") && env_has("tr_mode2"), "and from its first start on that is written down");
    world_new();
    W->old_device = true;
    v = SG_TRANSPORT_TOR_STRICT;
    smp_storage_save_blob("tr_mode", &v, 1);
    fault(F_ALWAYS, "tr_mode");
    bool s = sg_transport_mode_settle();
    good();
    CHECK(!s && sg_transport_mode_load(&m) && m == SG_TRANSPORT_TOR_STRICT, "a device of today with Tor whose mode does not read: nothing is written down for it");
}

/* ---- home relay, servers ---- */

static void relays(void)
{
    static const uint8_t h[32] = { 1, 2, 3 };
    int bad = 0, runs = 0;
    static const char *const K[] = { "home_relay", "home_relay2" };
    for (int k = 0; k < 2; k++) {
        for (int f = 0; f < FAULTS; f++) {
            world_new();
            home_relay_set("relay.example", 5223, h, true);
            start();
            memset(&home_relay, 0, sizeof(home_relay));
            fault(f, K[k]);
            int r = home_relay_load();
            /* found, or not known: never "none", which is answered with another relay */
            bad += f == F_ALL ? r != HOME_RELAY_UNREADABLE : r != HOME_RELAY_FOUND || strcmp(home_relay.host, "relay.example") != 0;
            good();
            start();
            memset(&home_relay, 0, sizeof(home_relay));
            bad += home_relay_load() != HOME_RELAY_FOUND || strcmp(home_relay.host, "relay.example") != 0;
            runs++;
        }
    }
    CHECK(!bad, "the home relay, each copy unreadable or dropped (%d starts): it stays, no other one takes its place", runs);

    world_new();
    smp_servers_init();
    int n = smp_servers_count();
    smp_server_t *s = smp_servers_get(0);
    snprintf(s->host, sizeof(s->host), "my.own.server");
    smp_servers_save();
    bad = 0;
    for (int f = 0; f < F_GONE; f++) {
        start();
        fault(f, "srv_list");
        smp_servers_init();
        bad += smp_servers_count() < 1;                         /* the device goes on */
        good();
        start();
        smp_servers_init();
        bad += smp_servers_count() != n || strcmp(smp_servers_get(0)->host, "my.own.server") != 0;
    }
    CHECK(!bad, "the server list unreadable in every way: presets for that run, then the user's list again");
}

/* ---- disappearing messages ---- */

static void say_timed(const char *id, int ttl)
{
    static char j[400];
    snprintf(j, sizeof(j), "{\"v\":\"1-16\",\"msgId\":\"%s\",\"event\":\"x.msg.new\",\"params\":{\"content\":{\"type\":\"text\",\"text\":\"text %s\"},\"ttl\":%d}}", id, id, ttl);
    peer_say(j, 2900, 1, &id);
}
static void timed(void)
{
    world_new();
    for (int i = 0; i < 4; i++) app_turn();
    CHECK(env_has("tmd_idx") && !env_has("tmd_scan"), "no disappearing message: there is a list all the same");
    for (int i = 0; i < 90; i++) {
        char id[16];
        snprintf(id, sizeof(id), "t%d", i);
        if (i % 9 == 0) say_timed(id, i < 45 ? 60 : 6000);
        else peer_text(id, "a message");
        relay_pump();
        W->qn = W->qh = W->on = 0;
        if (i == 60) user_reads();              /* their timers start; the later ones are unread */
    }
    int started = 0, total = timed_count(&started);
    CHECK(total == 10 && started == 7, "ten messages with a timer, seven of them read");
    world_base();
    int bad = 0;
    static const char *const how[] = { "it does not answer in this start", "no memory for it", "NVS dropped it", "NVS dropped it, the power goes while it is made again",
                                       "NVS dropped it, no card in this start", "the firmware before has none" };
    for (int f = 0; f < 6; f++) {
        world_rollback();
        if (f == 0) env_unread(RD_ALWAYS, "tmd_idx", false);
        else if (f == 1) env_unread(RD_NOMEM, "tmd_idx", false);
        else if (f == 5) smp_storage_delete("tmd_idx");
        else env_damage("tmd_idx");
        if (f == 4) HE->no_card = true;
        world_boot();
        app_turn();
        say_timed("during", 6000);
        relay_pump();
        good();
        if (f == 3) { app_turn(); world_boot(); app_turn(); world_boot(); }
        if (f == 4) { HE->no_card = false; world_boot(); }
        if (f < 2) world_boot();
        for (int i = 0; i < W->qn; i++) W->q[i].tries = 0;
        relay_pump();
        for (int i = 0; i < 40; i++) { app_turn(); HE->now++; }
        total = timed_count(&started);
        HE->now += 100;
        app_turn();
        /* t0 to t36 were read and had 60 s; the others are there */
        int left = 0, gone = 0;
        for (int i = 0; i < 90; i += 9) {
            char t[24], names[120];
            snprintf(t, sizeof(t), "text t%d\"", i);
            t[strlen(t) - 1] = '\0';
            bool there = env_scan(t, names, sizeof(names)) > 0;
            if (i < 45) gone += !there;
            else left += there;
        }
        bool r = total == 11 && started == 7 && gone == 5 && left == 5 && timed_count(NULL) == 6 && !env_has("tmd_scan");
        if (!r) printf("     (%d in the list, %d started, %d gone in time, %d left)\n", total, started, gone, left);
        CHECK(r, "the list of disappearing messages, %s: every timer is there and what is due goes", how[f]);
        bad += !r;
    }
    (void)bad;
}

/* ---- the chats' key ---- */

/* a step of the ratchet that a cut stopped: its journal is there. When it
 * does not read, only its contact waits */
static void journal(void)
{
    static const char *const key = "rj_05";
    int made = 0;
    for (int f = 0; f < F_GONE; f++) {
        world_new();
        contact_t *o = &contacts_db.contacts[9];        /* another one, of whom nothing is wrong */
        o->active = 1;
        snprintf(o->name, sizeof(o->name), "Another");
        contacts_db.num_contacts++;
        save_contacts_to_nvs();
        /* an answer: the post-quantum part moves, too, and both parts are one step */
        user_text("a question");
        app_settle();
        peer_read();
        W->on = 0;
        world_base();
        /* the power goes right after the write that decides over the step */
        for (long k = 0; k < 60; k++) {
            world_rollback();
            world_boot();
            peer_text("half", "stopped half way");
            HE->steps = 0;
            HE->at = k;
            HE->mode = CUT_WHOLE;
            HE->armed = true;
            if (__builtin_setjmp(HE->jb) == 0) relay_pump();
            HE->armed = false;
            HE->mode = CUT_NONE;
            if (env_has(key)) break;
        }
        if (!env_has(key)) continue;
        made++;
        fault((fault_t)f, key);
        if (f == F_ALL) env_unread(RD_ALWAYS, key, false);      /* everything: contacts() */
        world_boot();
        const bool once = f == F_ONCE;          /* the second try reads */
        bool there = contacts_db.contacts[9].active && !contact_unreadable(9);
        CHECK(there && contact_unreadable(SLOT) == !once, "a ratchet's journal, %s: %s", FAULT[f],
              once ? "its contact works" : "only its contact cannot be read");
        user_text("typed meanwhile");
        app_turn();
        good();
        CHECK(env_has(key) || once, "a ratchet's journal, %s: it stays", FAULT[f]);
        world_boot();
        relay_pump();
        peer_text("after", "after it");
        relay_pump();
        user_text("typed after it");
        app_settle();
        peer_read();
        snap_t s;
        snap_take(&s);
        CHECK(!contact_unreadable(SLOT) && !W->peer_bad && snap_find(&s, "half", 0) >= 0 && snap_find(&s, "after", 0) >= 0,
              "a ratchet's journal, %s: at the next start both go on", FAULT[f]);
    }
    CHECK(made == F_GONE, "a ratchet's journal: %d kinds of faults were tried", made);
}

static void chat_key(void)
{
    static const char *const K[] = { "hist_mk", "hist_mk2", "hs_05" };
    world_new();
    peer_text("a", "an old message");
    relay_pump();
    world_base();
    snap_t *s = malloc(sizeof(*s));
    int bad = 0;
    for (int k = 0; k < 3; k++) {
        for (int f = 0; f < FAULTS; f++) {
            if (f == F_ALL) continue;
            world_rollback();
            fault(f, K[k]);
            world_boot();
            peer_text("b", "a new one");
            relay_pump();
            good();
            world_boot();
            W->q[W->qh].tries = 0;
            relay_pump();
            snap_take(s);
            bad += !s->open || snap_find(s, "a", 0) < 0 || snap_find(s, "b", 0) < 0;
        }
    }
    CHECK(!bad, "the chats' key, each copy, and a chat's salt, unreadable or dropped: the old chat opens, a new message is in it");
    world_rollback();
    env_unread(RD_ALWAYS, "", true);
    world_boot();
    good();
    world_boot();
    snap_take(s);
    CHECK(snap_find(s, "a", 0) >= 0, "nothing answers in one start: no new key, the chat is there again");
    /* both copies dropped: the chat cannot come back, but it is not given up at once */
    world_rollback();
    env_damage(K[0]);
    env_damage(K[1]);
    world_boot();
    peer_text("b", "a new one");
    relay_pump();
    bool kept = !relay_empty() && !env_has("hist_mk");
    world_boot();
    relay_pump();
    kept = kept && !relay_empty() && !env_has("hist_mk");
    world_boot();
    W->q[W->qh].tries = 0;
    relay_pump();
    snap_take(s);
    CHECK(kept && relay_empty() && snap_find(s, "b", 0) >= 0 && env_has("hist_mk") && env_has("hist_mk2") && !env_has("hist_miss"),
          "both dropped: the relay keeps the message until a second start does not find the key either, then the chat goes on");
    free(s);
}

/* ---- a write the card refuses every time (Phone 39b) ---- */

static void refused(void)
{
    int runs = 0, gone = 0, twice = 0;
    for (long at = 0; at < 200; at++) {
        world_new();
        world_base();
        world_rollback();
        world_boot();
        peer_text("kept", "a message the card does not take");
        HE->steps = 0;
        HE->at = at;
        HE->refused = 0;
        HE->mode = CUT_ERR_SAME;
        HE->armed = false;
        relay_pump();
        HE->mode = CUT_NONE;
        const bool hit = HE->refused != 0;
        const bool over = HE->steps <= at;
        /* the relay asks again and again while the card goes on refusing */
        for (int r = 0; r < 8; r++) {
            for (int i = 0; i < W->qn; i++) W->q[i].tries = 0;
            relay_pump();
            app_settle();
            HE->now += 70;
        }
        HE->refused = 0;
        for (int i = 0; i < W->qn; i++) W->q[i].tries = 0;
        relay_pump();
        app_settle();
        snap_t *s = calloc(1, sizeof(*s));
        snap_take(s);
        int i = snap_find(s, "kept", 0);
        gone += i < 0;
        twice += i >= 0 && snap_find(s, "kept", i + 1) >= 0;
        free(s);
        runs += hit;
        if (over) break;
    }
    CHECK(runs > 2 && !gone && !twice, "a received message, the card refusing one of its writes every time, "
          "in %d places: it comes, once", runs);
}

/* ---- an App's records (Apps 19): three answers, and never the wrong one ---- */

#define AP "lab.app"
static int app_is(const char *name)
{
    char b[64] = "";
    size_t n = 0;
    int rc = sg_app_store_load(AP, name, (uint8_t *)b, sizeof(b), &n);
    return rc == SG_APP_STORE_OK ? b[0] : rc;
}
static int app_put(const char *name, const char *v, sg_app_store_kind_t k)
{
    return sg_app_store_save(AP, name, (const uint8_t *)v, strlen(v) + 1, k);
}

static void app_records(void)
{
    enum { NOT = SG_APP_STORE_NOT_NOW, NONE = SG_APP_STORE_NONE };
    const sg_app_store_kind_t L = SG_APP_STORE_LARGE, S = SG_APP_STORE_SMALL;
    world_new();
    CHECK(app_is("big") == NONE && app_is("keys") == NONE, "App records: nothing stored, never there");
    bool ok = app_put("big", "1 first", L) == 0 && app_put("keys", "1 first", S) == 0 && app_put("big", "2 second", L) == 0;
    CHECK(ok && app_is("big") == '2' && app_is("keys") == '1', "App records: a large and a small one");
    uint8_t b[4];
    size_t n = 0;
    CHECK(sg_app_store_load(AP, "big", b, 3, &n) == SG_APP_STORE_LONG && n == 3 && memcmp(b, "2 s", 3) == 0, "App records: longer than the room, its first bytes");
    n = 0;
    CHECK(sg_app_store_load("lab.ap", "pbig", b, 3, &n) == NONE && sg_app_store_load("lab.other", "big", b, 3, &n) == NONE, "App records: another App has none of them");
    CHECK(app_put("big", "x", S) == SG_APP_STORE_ARG && app_is("big") == '2', "App records: a large one does not become a small one");
    start();
    CHECK(app_is("big") == '2' && app_is("keys") == '1', "App records: after a restart");

    HE->no_card = true;
    start();
    CHECK(app_is("big") == NOT && app_is("new") == NONE && app_is("keys") == '1', "no card: not readable now, and what never was is still never");
    CHECK(app_put("big", "3 third", L) == NOT, "no card: nothing is stored");
    HE->no_card = false;
    start();
    CHECK(app_is("big") == '2' && app_is("keys") == '1', "the card is back: as it was");
    env_other_card();
    start();
    CHECK(app_is("big") == NOT, "another card: not readable now");
    env_other_card();
    start();
    CHECK(app_is("big") == '2', "the first card again: as it was");

    for (int f = 0; f < F_GONE; f++) {
        fault((fault_t)f, "app_recs");
        start();
        int is = app_is("big"), none = app_is("new"), put = f == F_ONCE ? NOT : app_put("big", "3 third", L);
        /* only the first of its two copies does not read: the second one tells,
         * and nothing is written over the first */
        bool fine = f == F_ALL ? is == NOT && none == NOT && put == NOT : is == '2' && none == NONE && put == NOT;
        good();
        start();
        CHECK(fine && app_is("big") == '2' && app_is("keys") == '1', "the list of them, %s: nothing is taken for none", FAULT[f]);
    }
    fault(F_GONE, "app_recs");
    start();
    CHECK(app_is("big") == '2', "the list of them, NVS dropped it: its second copy");
    char key[13][16];
    int keys = 0;
    for (int i = 0; i < KV_MAX && keys < 13; i++) if (HE->kv[i].v && strncmp(HE->kv[i].k, "as_", 3) == 0) snprintf(key[keys++], 16, "%s", HE->kv[i].k);
    CHECK(keys == 2, "a small one is stored twice");
    fault(F_GONE, key[0]);
    start();
    CHECK(app_is("keys") == '1', "a small one, NVS dropped it: its second copy");
    fault(F_GONE, key[0]);
    fault(F_GONE, key[1]);
    start();
    CHECK(app_is("keys") == NOT, "a small one, both dropped: not readable, never \"never there\"");
    CHECK(app_put("keys", "4 anew", S) == 0 && app_is("keys") == '4', "and the App may store it anew");
    CHECK(sg_app_store_wipe(AP) == 0 && app_is("big") == NONE && app_is("keys") == NONE, "removed: never there");
    ok = app_put("big", "1 first", L) == 0 && app_put("big", "2 second", L) == 0 && app_put("keys", "1 first", S) == 0;
    HE->no_card = true;
    start();
    CHECK(ok && sg_app_store_wipe(AP) == NOT && app_is("big") == NONE && app_is("keys") == NONE, "removed without a card: not called done, but nothing of it is there any more");
    CHECK(app_put("big", "6 new", L) == NOT, "and nothing new takes its place before it is destroyed");
    HE->no_card = false;
    start();
    CHECK(app_is("big") == NONE && app_put("big", "7 new", L) == 0 && app_is("big") == '7' && app_put("keys", "7 new", L) == 0 && app_is("keys") == '7',
          "the card is back: the App begins anew, a record may be of the other kind");
    start();
    CHECK(app_is("big") == '7' && sg_app_store_wipe(AP) == 0 && app_is("big") == NONE, "and is removed for good");

    uint8_t pk[32], pk2[32], sig[64];
    ok = sg_app_identity(pk) == 0 && sg_app_identity_sign((const uint8_t *)"list", 4, sig) == 0;
    CHECK(ok && crypto_sign_verify_detached(sig, (const uint8_t *)"list", 4, pk) == 0, "the identity signs");
    start();
    CHECK(sg_app_identity(pk2) == 0 && memcmp(pk, pk2, 32) == 0, "the identity is the same after a restart");
    fault(F_ALWAYS, "id_seed");
    start();
    env_unread(RD_ALWAYS, "", true);
    CHECK(sg_app_identity(pk2) != 0, "the identity does not read: no new one is made");
    good();
    start();
    CHECK(sg_app_identity(pk2) == 0 && memcmp(pk, pk2, 32) == 0, "and it is there again");

    /* a lock while the App host still takes a step */
    ok = app_put("big", "5 last", L) == 0 && sg_app_store_end(0);
    char files[4][13];
    CHECK(ok && app_is("big") == NOT && app_put("big", "6 late", L) == NOT && sg_app_store_wipe(AP) == NOT && sg_app_identity(pk2) != 0 &&
          sg_app_store_own_files(files, 4) == -1, "the profile goes: no call begins any more, and none says that nothing is there");
    start();
    CHECK(app_is("big") == '5', "opened again: as it was");
}

int main(int argc, char **argv)
{
    env_init();
    T = calloc(1, sizeof(*T));
    if (argc > 1 && strcmp(argv[1], "-v") == 0) HE->verbose = true;
    records();
    contacts();
    mode();
    relays();
    timed();
    chat_key();
    journal();
    refused();
    app_records();
    printf("%d ok, %d failed\n%s\n", T->ok, T->failed, T->failed ? "FAIL" : "PASS");
    return T->failed != 0;
}
