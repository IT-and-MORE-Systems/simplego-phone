/**
 * SimpleGo - sg_test_hist.c
 * Test builds (Phone 38): what is stored, for a comparison with the other
 * side after a power cut, and changes to it from the console.
 *
 *   hist SLOT N         the last N lines of a chat, each with its place,
 *                       direction, status, flags, length and the first bytes
 *                       of the text's SHA-256, never the text
 *   edit SLOT TEXT      the last own text that can be edited gets this text
 *   del SLOT            the last own message is deleted for both
 *   react SLOT          a reaction to the last received message
 *   clear SLOT          the chat is cleared
 *   unread KEY          this record does not read from now on, also over a
 *                       lock and a restart; unread alone: it does again
 *   note new TEXT       a note; note set TEXT: the last one gets this text;
 *                       note del: the last one goes; note list: as hist
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "sg_test_hist.h"

#include "sdkconfig.h"
#if CONFIG_SIMPLEGO_TEST_LINK_PASTE

#include "sg_storage.h"
#include "sg_vault.h"
#include "simplego_core.h"
#include "smp_history.h"
#include "smp_storage.h"
#include "smp_chat_local.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "sodium.h"

static const char *TAG = "THIST";

typedef enum { DO_NONE = 0, DO_HIST, DO_EDIT, DO_DEL, DO_REACT } do_t;
static volatile do_t s_do;
static int s_slot, s_n;
static char s_text[200];
static uint32_t s_total;
static history_message_t *s_found;

static void sha8(const char *t, size_t n, char out[17])
{
    uint8_t h[32];
    crypto_hash_sha256(h, (const uint8_t *)t, n);
    for (int i = 0; i < 8; i++) snprintf(out + 2 * i, 3, "%02x", h[i]);
}

static bool print(const history_message_t *m, void *ctx)
{
    uint32_t *i = ctx;
    if ((*i)++ + (uint32_t)s_n < s_total) return true;
    char h[17];
    sha8(m->text, strlen(m->text), h);
    // log-ok: test builds only; the first bytes of a SHA-256 of lab data
    ESP_LOGI(TAG, "H %lu %s st%u fl%02x len%u %s re%u", (unsigned long)(*i - 1), m->direction ? "in" : "out",
             m->delivery_status, m->flags, (unsigned)strlen(m->text), h, (unsigned)strlen(m->reactions));
    return true;
}

static bool find(const history_message_t *m, void *ctx)
{
    (void)ctx;
    if (m->flags & (HISTORY_FLAG_REMOVED | HISTORY_FLAG_DELETED | HISTORY_FLAG_INFO_REC) || !m->msg_id[0]) return true;
    if (s_do == DO_REACT ? m->direction != HISTORY_DIR_RECEIVED
                         : m->direction != HISTORY_DIR_SENT || m->delivery_status == HISTORY_STATUS_PENDING) return true;
    *s_found = *m;
    return true;
}

static esp_err_t walk(bool (*fn)(const history_message_t *m, void *ctx), void *ctx)
{
    history_walk_t w = { 0 };
    esp_err_t e;
    while ((e = smp_history_walk((uint8_t)s_slot, &w, 64, fn, ctx)) == ESP_OK) {}
    return e == ESP_ERR_NOT_FOUND ? ESP_OK : e;
}

void sg_test_hist_run(void)
{
    if (s_do == DO_NONE) return;
    int64_t t0 = esp_timer_get_time();
    if (s_do == DO_HIST) {
        uint16_t total = 0, unread = 0;
        smp_history_get_counts((uint8_t)s_slot, &total, &unread);
        uint32_t i = 0;
        esp_err_t e;
        s_total = total;
        if (s_n <= HISTORY_MAX_LOAD) {              /* as the chat's page loads it */
            history_message_t *m = heap_caps_calloc(HISTORY_MAX_LOAD, sizeof(*m), MALLOC_CAP_SPIRAM);
            int k = 0;
            e = m ? smp_history_load_recent((uint8_t)s_slot, m, s_n, &k) : ESP_ERR_NO_MEM;
            i = total - (uint32_t)k;
            for (int j = 0; e == ESP_OK && j < k; j++) print(&m[j], &i);
            if (m) sodium_memzero(m, HISTORY_MAX_LOAD * sizeof(*m));
            heap_caps_free(m);
        } else {
            e = walk(print, &i);
        }
        s_total = i;
        ESP_LOGI(TAG, "hist %d end: %s, %lu line(s), counted %u, unread %u, %lld ms", s_slot, esp_err_to_name(e),
                 (unsigned long)s_total, total, unread, (long long)((esp_timer_get_time() - t0) / 1000));
        s_do = DO_NONE;
        return;
    }
    /* among the last ones, as the chat's page shows them */
    s_found = heap_caps_calloc(1, sizeof(*s_found), MALLOC_CAP_SPIRAM);
    history_message_t *m = heap_caps_calloc(HISTORY_MAX_LOAD, sizeof(*m), MALLOC_CAP_SPIRAM);
    int k = 0;
    bool ok = s_found && m && smp_history_load_recent((uint8_t)s_slot, m, HISTORY_MAX_LOAD, &k) == ESP_OK;
    for (int i = 0; ok && i < k; i++) find(&m[i], NULL);
    ok = ok && s_found->msg_id[0];
    if (m) sodium_memzero(m, HISTORY_MAX_LOAD * sizeof(*m));
    heap_caps_free(m);
    static uint32_t seq = 0x60000000u;
    if (ok && s_do == DO_EDIT) ok = sg_msg_edit(s_slot, s_found->msg_id, s_text, ++seq);
    else if (ok && s_do == DO_DEL) ok = sg_msg_delete_for_all(s_slot, s_found->msg_id, ++seq);
    else if (ok) ok = sg_msg_react(s_slot, s_found->msg_id, "\xF0\x9F\x91\x8D", true, ++seq);
    ESP_LOGI(TAG, "change of a message: %s", ok ? "asked for" : "nothing to change");
    if (s_found) {
        sodium_memzero(s_found, sizeof(*s_found));
        heap_caps_free(s_found);
        s_found = NULL;
    }
    s_do = DO_NONE;
}

static bool note_line(const char *l)
{
    static uint32_t last;
    int64_t t0 = esp_timer_get_time();
    if (strcmp(l, "list") == 0 || !last || strcmp(l, "del") == 0) {
        sg_note_info_t *n = heap_caps_calloc(SG_VAULT_MAX_NOTES, sizeof(*n), MALLOC_CAP_SPIRAM);
        char *t = heap_caps_calloc(1, SG_NOTE_TEXT_MAX, MALLOC_CAP_SPIRAM);
        int k = n && t ? sg_vault_list(n, SG_VAULT_MAX_NOTES) : -1;
        for (int i = 0; i < k; i++) {
            char h[17] = "", title[SG_NOTE_TITLE_MAX];
            int rc = sg_vault_read(n[i].id, title, sizeof(title), t, SG_NOTE_TEXT_MAX, NULL);
            sha8(t, strlen(t), h);
            if (l[0] == 'l') ESP_LOGI(TAG, "N %d rc%d len%u %s", i, rc, (unsigned)strlen(t), h);
        }
        if (k > 0) last = n[0].id;                  /* the newest first */
        if (l[0] == 'l') ESP_LOGI(TAG, "notes end: %d", k);
        heap_caps_free(n);
        heap_caps_free(t);
        if (l[0] == 'l') return true;
    }
    uint32_t id = strncmp(l, "set ", 4) == 0 ? last : 0;
    int rc = -1;
    if (strcmp(l, "del") == 0) {
        rc = last ? sg_vault_delete(last) : -1;
        last = 0;
    } else if (strncmp(l, "new ", 4) == 0 || strncmp(l, "set ", 4) == 0) {
        rc = sg_vault_write(&id, "Lab note", l + 4);
        if (rc == 0) last = id;
    } else {
        return false;
    }
    ESP_LOGI(TAG, "note: rc %d in %lld us", rc, (long long)(esp_timer_get_time() - t0));
    return true;
}

bool sg_test_hist_line(const char *line)
{
    int slot = -1, n = 0, at = 0;
    do_t d = DO_NONE;
    if (strncmp(line, "note ", 5) == 0) return note_line(line + 5);
    if (strncmp(line, "unread", 6) == 0 && (!line[6] || line[6] == ' ')) {
        smp_storage_test_unread(line[6] ? line + 7 : "");
        ESP_LOGW(TAG, "a record does not read: %s", line[6] ? line + 7 : "none");   // log-ok: a record's name
        return true;
    }
    if (sscanf(line, "clear %d", &slot) == 1) {
        ESP_LOGI(TAG, "clearing asked for");
        smp_request_clear_history(slot);
        return true;
    }
    if (sscanf(line, "hist %d %d", &slot, &n) == 2) d = DO_HIST;
    else if (sscanf(line, "edit %d %n", &slot, &at) == 1 && at && line[at]) d = DO_EDIT;
    else if (sscanf(line, "del %d", &slot) == 1) d = DO_DEL;
    else if (sscanf(line, "react %d", &slot) == 1) d = DO_REACT;
    else return false;
    if (s_do != DO_NONE) {
        ESP_LOGW(TAG, "busy");
        return true;
    }
    s_slot = slot;
    s_n = n;
    snprintf(s_text, sizeof(s_text), "%s", d == DO_EDIT ? line + at : "");
    s_do = d;
    return true;
}

#else

bool sg_test_hist_line(const char *line)
{
    (void)line;
    return false;
}

void sg_test_hist_run(void)
{
}

#endif
