/**
 * SimpleGo - test_timed.c
 * Phone 18s: disappearing messages (components/simplego_core/state/
 * smp_timed.c) with the history and the sealed records in memory: a
 * received message's timer starts when its chat is read, not before; only
 * what is due goes, in any order of times; the list survives a restart
 * (RAM gone, the record kept) and what fell due meanwhile goes first;
 * without a clock only what was due by the last known time goes; a
 * deleted contact's entries go; a full list refuses.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "smp_timed.h"
#include "smp_history.h"
#include "smp_storage.h"
#include "simplego_core.h"
#include "esp_timer.h"
#include "nvs.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int s_fail, s_ok;
#define CHECK(c, msg) do { if (c) { s_ok++; printf("ok   %s\n", msg); } \
                           else { s_fail++; printf("FAIL %s (line %d)\n", msg, __LINE__); } } while (0)

/* ---- the history: one message per (slot, id) ---- */

#define HMAX 400
static struct {
    int slot;
    history_message_t m;
    bool used;
} s_h[HMAX];

static void hist_add(int slot, const char *id, int32_t ttl)
{
    for (int i = 0; i < HMAX; i++) {
        if (!s_h[i].used) {
            s_h[i].used = true;
            s_h[i].slot = slot;
            memset(&s_h[i].m, 0, sizeof(s_h[i].m));
            snprintf(s_h[i].m.msg_id, sizeof(s_h[i].m.msg_id), "%s", id);
            snprintf(s_h[i].m.text, sizeof(s_h[i].m.text), "text of %s", id);
            s_h[i].m.text_len = (uint16_t)strlen(s_h[i].m.text);
            s_h[i].m.ttl = ttl;
            s_h[i].m.direction = HISTORY_DIR_RECEIVED;
            return;
        }
    }
}

static history_message_t *hist(int slot, const char *id)
{
    for (int i = 0; i < HMAX; i++) {
        if (s_h[i].used && s_h[i].slot == slot && strcmp(s_h[i].m.msg_id, id) == 0) return &s_h[i].m;
    }
    return NULL;
}

esp_err_t smp_history_update_by_id(uint8_t slot, const char *msg_id, history_update_fn fn, void *ctx)
{
    history_message_t *m = hist(slot, msg_id);
    if (!m) return ESP_ERR_NOT_FOUND;
    fn(m, ctx);
    return ESP_OK;
}

esp_err_t smp_history_remove_by_id(uint8_t slot, const char *msg_id, history_update_fn fn, void *ctx)
{
    return smp_history_update_by_id(slot, msg_id, fn, ctx);
}

/* Phone 34: a lock on its way: yes from the ask after the next n on (-1: none) */
static int s_stop_at = -1;
bool smp_tasks_stopping(void);
bool smp_tasks_stopping(void)
{
    if (s_stop_at < 0) return false;
    if (s_stop_at == 0) return true;
    s_stop_at--;
    return false;
}

/* ---- the sealed records: one blob per key ---- */

static struct {
    char key[16];
    uint8_t *b;
    size_t n;
} s_rec[4];
static int s_writes;
static bool s_refuse;           /* the key store takes nothing */

bool smp_storage_exists(const char *key)
{
    for (int i = 0; i < 4; i++) if (s_rec[i].b && strcmp(s_rec[i].key, key) == 0) return true;
    return false;
}

esp_err_t smp_storage_save_blob(const char *key, const void *data, size_t len)
{
    if (s_refuse) return ESP_FAIL;
    for (int i = 0; i < 4; i++) {
        if (!s_rec[i].b || strcmp(s_rec[i].key, key) == 0) {
            free(s_rec[i].b);
            snprintf(s_rec[i].key, sizeof(s_rec[i].key), "%s", key);
            s_rec[i].b = malloc(len);
            memcpy(s_rec[i].b, data, len);
            s_rec[i].n = len;
            s_writes++;
            return ESP_OK;
        }
    }
    return ESP_FAIL;
}

esp_err_t smp_storage_load_blob(const char *key, void *buf, size_t buf_len, size_t *out_len)
{
    for (int i = 0; i < 4; i++) {
        if (s_rec[i].b && strcmp(s_rec[i].key, key) == 0) {
            if (s_rec[i].n > buf_len) return ESP_FAIL;
            memcpy(buf, s_rec[i].b, s_rec[i].n);
            if (out_len) *out_len = s_rec[i].n;
            return ESP_OK;
        }
    }
    return ESP_ERR_NVS_NOT_FOUND;
}
esp_err_t smp_storage_save_blob_sync(const char *key, const void *data, size_t len) { return smp_storage_save_blob(key, data, len); }
bool smp_storage_gone(const char *key) { (void)key; return false; }
bool smp_storage_sd_available(void) { return true; }
int64_t esp_timer_get_time(void) { return 0; }

/* a missing list is made again from the chats: tests/host/cut/test_unreadable.c */
bool sg_contact_is_active(int idx) { (void)idx; return false; }
esp_err_t smp_history_walk(uint8_t slot, history_walk_t *w, int max, bool (*fn)(const history_message_t *m, void *ctx), void *ctx)
{
    (void)slot; (void)w; (void)max; (void)fn; (void)ctx;
    return ESP_ERR_NOT_FOUND;
}

esp_err_t smp_storage_delete(const char *key)
{
    for (int i = 0; i < 4; i++) {
        if (s_rec[i].b && strcmp(s_rec[i].key, key) == 0) {
            free(s_rec[i].b);
            s_rec[i].b = NULL;
            s_rec[i].key[0] = '\0';
            s_writes++;
        }
    }
    return ESP_OK;
}

/* ---- what went ---- */

static char s_gone[64][HISTORY_MSG_ID_MAX];
static int s_ngone;

static void gone(int slot, const char *id)
{
    (void)slot;
    if (s_ngone < 64) snprintf(s_gone[s_ngone++], HISTORY_MSG_ID_MAX, "%s", id);
}

static bool removed(int slot, const char *id)
{
    history_message_t *m = hist(slot, id);
    return m && (m->flags & HISTORY_FLAG_REMOVED) && m->text_len == 0 && m->text[0] == '\0';
}

/* the module's RAM state, as the P4's lock or a restart drops it */
void timed_test_reset(void);

int main(void)
{
    const int64_t T = 1796947920;   /* 2026-12-11 00:12:00 UTC */

    /* received: the timer waits for the reading */
    hist_add(2, "a1", 30);
    hist_add(2, "a2", 300);
    hist_add(3, "b1", 30);
    CHECK(timed_note(2, "a1", 30, 0) && timed_note(2, "a2", 300, 0) && timed_note(3, "b1", 30, 0),
          "three received messages with a timer noted");
    int started = -1;
    CHECK(timed_count(&started) == 3 && started == 0 && timed_next() == 0, "no timer runs before the chat is read");
    CHECK(timed_run(T + 100000, gone) == 0 && !removed(2, "a1"), "unread: nothing goes, however late");

    /* the chat of slot 2 is read at T: its two timers start, slot 3's not */
    timed_read(2, T);
    CHECK(hist(2, "a1")->delete_at == T + 30 && hist(2, "a2")->delete_at == T + 300 &&
              hist(3, "b1")->delete_at == 0,
          "read at T: deleteAt = T + ttl in the history, only for the chat read");
    CHECK(timed_count(&started) == 3 && started == 2 && timed_next() == T + 30, "the next one is due at T + 30");
    timed_read(2, T + 10);
    CHECK(hist(2, "a1")->delete_at == T + 30, "reading again does not move a started timer");

    /* only what is due goes */
    s_ngone = 0;
    CHECK(timed_run(T + 29, gone) == 0 && !removed(2, "a1"), "at T + 29: nothing");
    CHECK(timed_run(T + 30, gone) == 1 && s_ngone == 1 && strcmp(s_gone[0], "a1") == 0 && removed(2, "a1") &&
              !removed(2, "a2"),
          "at T + 30: a1 goes (text and reactions wiped, marked removed), a2 stays");
    CHECK(timed_run(T + 31, gone) == 0 && s_ngone == 1, "it goes once");

    /* a restart: RAM gone, the record kept; a2 fell due while it was off */
    timed_test_reset();
    s_ngone = 0;
    CHECK(timed_count(&started) == 2 && started == 1, "after a restart: the list read back (2, one started)");
    CHECK(timed_run(T + 400, gone) == 1 && removed(2, "a2") && s_ngone == 1,
          "overdue after the restart: a2 goes on the first run (before the chat list)");

    /* no clock: only what was due by the last known time */
    hist_add(4, "c1", 60);
    hist_add(4, "c2", 600);
    timed_note(4, "c1", 60, 0);
    timed_note(4, "c2", 600, 0);
    timed_read(4, T + 1000);               /* c1 due T+1060, c2 due T+1600 */
    timed_run(T + 1100, NULL);              /* c1 goes, last seen T+1100 */
    CHECK(removed(4, "c1") && !removed(4, "c2"), "c1 went at its time");
    timed_run(T + 2000, NULL);              /* c2 (due T+1600) goes; last seen T+2000 */
    hist_add(4, "c3", 60);
    timed_note(4, "c3", 60, 0);
    timed_read(4, T + 1200);               /* c3 due T+1260 */
    timed_test_reset();
    /* the clock is not set after the restart: the last seen time stored */
    int k = timed_run(0, NULL);
    CHECK(k >= 1 && removed(4, "c3") && removed(4, "c2"),
          "no clock: what was due by the last stored time goes (c2, c3)");

    /* Phone 34: a lock in the middle: the rest stays noted and goes later */
    hist_add(7, "e1", 30);
    hist_add(7, "e2", 30);
    timed_note(7, "e1", 30, T + 2100);
    timed_note(7, "e2", 30, T + 2100);
    int before = timed_count(NULL);
    s_stop_at = 1;
    CHECK(timed_run(T + 2200, NULL) == 1 && timed_count(NULL) == before - 1 &&
              removed(7, "e1") + removed(7, "e2") == 1,
          "a lock after the first of two due: one went, the other is still noted");
    s_stop_at = -1;
    timed_test_reset();
    CHECK(timed_run(T + 2200, NULL) == 1 && removed(7, "e1") && removed(7, "e2"), "it goes after the next start");

    /* sent with a started timer, a contact deleted */
    hist_add(5, "d1", 30);
    hist_add(5, "d2", 30);
    timed_note(5, "d1", 30, T + 5000);
    timed_note(5, "d2", 30, T + 5000);
    timed_slot_gone(5);
    CHECK(timed_run(T + 6000, NULL) == 0 && !removed(5, "d1"), "a deleted contact's entries are gone from the list");

    /* full (b1 of slot 3 was never read: it still waits) */
    CHECK(timed_count(&started) == 1 && started == 0 && hist(3, "b1")->delete_at == 0,
          "the unread b1 still waits, its timer not started");
    timed_slot_gone(3);
    bool all = true;
    char id[16];
    for (int i = 0; i < TIMED_MAX; i++) {
        snprintf(id, sizeof(id), "f%d", i);
        all &= timed_note(6, id, 30, 0) == TIMED_OK;
    }
    CHECK(all && timed_note(6, "one-more", 30, 0) == TIMED_FULL, "TIMED_MAX entries, the next one refused");
    timed_slot_gone(6);
    CHECK(timed_count(NULL) == 0, "empty again");
    /* Phone 38: a message the relay delivers again is noted again */
    timed_note(8, "g1", 30, 0);
    timed_read(8, T + 9000);
    int64_t due = timed_next();
    CHECK(due == T + 9030 && timed_note(8, "g1", 30, 0) == TIMED_OK && timed_next() == due && timed_count(NULL) == 1,
          "noted again: the running timer is not set back");
    s_refuse = true;
    CHECK(timed_note(8, "g2", 30, 0) == TIMED_NOT_STORED, "a list that is not stored says so");
    s_refuse = false;
    CHECK(timed_note(8, "g2", 30, 0) == TIMED_OK && timed_count(NULL) == 2, "and takes the message the next time");
    timed_slot_gone(8);
    /* Phone 38: the record stays, or a list NVS dropped would look the same */
    bool empty = false;
    for (int i = 0; i < 4; i++) empty |= s_rec[i].b && strcmp(s_rec[i].key, "tmd_idx") == 0 && s_rec[i].n == 11 && s_rec[i].b[2] == 0;
    CHECK(empty, "an empty list is a record that names no message");

    printf("%d ok, %d failed\n", s_ok, s_fail);
    return s_fail ? 1 : 0;
}
