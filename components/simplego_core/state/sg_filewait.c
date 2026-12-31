/**
 * SimpleGo - sg_filewait.c
 * Descriptions that are not complete yet (sg_filewait.h)
 *
 * Each part is a file of its own on the card, sealed like the Vault's index;
 * none is ever changed. The record "fwait" names the files that wait and how
 * many parts of each are there. Order: the part's file, then the record; so
 * after a power cut a part is there whole, or its message comes again.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "sg_filewait.h"
#include "core_platform.h"
#include "sg_cardfile.h"
#include "sg_entropy.h"
#include "sg_profile.h"
#include "sg_profile_keys.h"
#include "smp_storage.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_log.h"
#include "nvs.h"               /* ESP_ERR_NVS_NOT_FOUND */
#include "sodium.h"

static const char *TAG = "SG_FWAIT";

#define REC         "fwait"
#define WAIT_MAX    64                  /* more than the table in RAM: a long time offline ends with many */
#define PART_MAX    (64u * 1024u)       /* one message: 16 KB of a frame, unpacked */
#define PREVIEW_MAX 14000u

typedef struct {
    uint32_t id;                        /* names the files: not the message's id */
    uint16_t parts;
    uint8_t contact;
    char msg_id[SG_XFTP_MSGID_MAX + 1];
} ent_t;
typedef struct {
    uint16_t n;                         /* the oldest first */
    ent_t e[WAIT_MAX];
} list_t;

/* part 0 begins with this, then the preview */
typedef struct {
    uint8_t ver, kind;
    uint32_t preview_len;
    uint64_t size;
    int32_t duration, ttl;
    char name[SG_XFTP_NAME_MAX];
} head_t;

/* False: it did not read, so it must not be written over */
static bool list_load(list_t *l)
{
    size_t n = 0;
    memset(l, 0, sizeof(*l));
    esp_err_t err = smp_storage_load_blob(REC, l, sizeof(*l), &n);
    if (err == ESP_OK && n >= sizeof(uint16_t) && l->n <= WAIT_MAX && n >= offsetof(list_t, e) + l->n * sizeof(ent_t))
        return true;
    memset(l, 0, sizeof(*l));
    return err == ESP_OK || err == ESP_ERR_NVS_NOT_FOUND || smp_storage_gone(REC);
}

static bool list_save(const list_t *l)
{
    if (!l->n) return !smp_storage_exists(REC) || smp_storage_delete(REC) == ESP_OK;
    return smp_storage_save_blob_sync(REC, l, offsetof(list_t, e) + l->n * sizeof(ent_t)) == ESP_OK;
}

static int at(const list_t *l, int contact, const char *msg_id)
{
    for (int i = 0; i < l->n; i++) {
        if (l->e[i].contact == (uint8_t)contact && (!msg_id || strcmp(l->e[i].msg_id, msg_id) == 0)) return i;
    }
    return -1;
}

static bool part_path(uint32_t id, int no, char *path, size_t cap, char n83[13])
{
    char logical[32];
    snprintf(logical, sizeof(logical), "fw_%08lx_%d.dat", (unsigned long)id, no);
    if (!sg_profile_file_name(logical, n83)) return false;
    snprintf(path, cap, "%s/%s", SG_PROFILE_DATA_DIR, n83);
    return true;
}

static void files_gone(const ent_t *e)
{
    char path[64], n83[13];
    /* one more: written, and the power went before the record said so */
    for (int no = 0; no <= e->parts; no++) {
        if (!part_path(e->id, no, path, sizeof(path), n83) || !sg_platform_storage_lock(3000)) return;
        sg_cardfile_destroy(path);
        sg_platform_storage_unlock();
    }
}

static void drop_at(list_t *l, int i)
{
    memmove(&l->e[i], &l->e[i + 1], (size_t)(l->n - i - 1) * sizeof(ent_t));
    memset(&l->e[--l->n], 0, sizeof(ent_t));
}

int sg_filewait_part(int contact, const char *msg_id, int no, const char *text, size_t len,
                      const sg_xftp_rx_info_t *info, const uint8_t *preview, size_t preview_len)
{
    if (len > PART_MAX || preview_len > PREVIEW_MAX || contact < 0 || contact > 255)
        return SG_FILEWAIT_STORED;                  /* refused elsewhere */
    bool card = false;                              /* a write the card did not take */
    list_t *l = malloc(sizeof(*l));
    size_t cap = sizeof(head_t) + preview_len + len + 1;
    uint8_t *pt = malloc(cap), *sealed = malloc(cap + SG_SEAL_OVERHEAD);
    bool ok = l && pt && sealed && list_load(l);
    int i = ok ? at(l, contact, msg_id) : -1;
    if (ok && no == 0 && i < 0) {
        if (l->n == WAIT_MAX) {             /* as the list in RAM: the oldest goes */
            files_gone(&l->e[0]);
            drop_at(l, 0);
            ok = list_save(l);
            card = !ok;
        }
        i = l->n;
        ent_t *e = &l->e[i];
        memset(e, 0, sizeof(*e));
        ok = ok && sg_entropy_fill((uint8_t *)&e->id, sizeof(e->id)) == SG_ENTROPY_OK;
        e->contact = (uint8_t)contact;
        snprintf(e->msg_id, sizeof(e->msg_id), "%s", msg_id);
    }
    if (ok && i >= 0 && no < l->e[i].parts) goto out;           /* it is there */
    ok = ok && i >= 0 && no == l->e[i].parts;
    if (ok) {
        size_t n = 0;
        if (no == 0) {
            head_t h;
            memset(&h, 0, sizeof(h));
            h.ver = 1;
            h.kind = (uint8_t)info->kind;
            h.preview_len = (uint32_t)preview_len;
            h.size = info->size;
            h.duration = info->duration;
            h.ttl = info->ttl;
            memcpy(h.name, info->name, sizeof(h.name));
            memcpy(pt, &h, sizeof(h));
            n = sizeof(h);
            if (preview_len) memcpy(pt + n, preview, preview_len);
            n += preview_len;
            sodium_memzero(&h, sizeof(h));
        }
        memcpy(pt + n, text, len);
        n += len;
        pt[n++] = 0;                        /* never empty */
        char path[64], n83[13];
        ok = part_path(l->e[i].id, no, path, sizeof(path), n83) && sg_profile_file_seal(n83, pt, n, sealed) == 0 &&
             sg_platform_storage_lock(3000);
        if (ok) {
            ok = sg_cardfile_put(path, sealed, n + SG_SEAL_OVERHEAD);
            card = !ok;
            sg_platform_storage_unlock();
        }
        if (ok) {
            l->e[i].parts = (uint16_t)(no + 1);
            if (l->n == i) l->n = (uint16_t)(i + 1);
            ok = list_save(l);
            card = !ok;
        }
    }
    if (!ok) ESP_LOGW(TAG, "a part of a file's description was not stored");
out:
    if (pt) sodium_memzero(pt, cap);
    free(pt);
    free(sealed);
    free(l);
    return ok ? SG_FILEWAIT_STORED : card ? SG_FILEWAIT_CARD : SG_FILEWAIT_NOT;
}

int sg_filewait_parts(int contact, const char *msg_id)
{
    if (!msg_id) return 0;
    list_t *l = malloc(sizeof(*l));
    bool ok = l && list_load(l);
    int i = ok ? at(l, contact, msg_id) : -1;
    int n = !ok ? -1 : i >= 0 ? l->e[i].parts : 0;
    free(l);
    return n;
}

int sg_filewait_load(int contact, const char *msg_id, int no, char **text, size_t *len, sg_xftp_rx_info_t *info,
                      uint8_t **preview, size_t *preview_len)
{
    *text = NULL;
    *len = 0;
    list_t *l = malloc(sizeof(*l));
    if (!l || !list_load(l)) {
        free(l);
        return -1;
    }
    int i = at(l, contact, msg_id);
    uint32_t id = i >= 0 ? l->e[i].id : 0;
    bool ok = i >= 0 && no < l->e[i].parts;
    free(l);
    char path[64], n83[13];
    uint8_t *raw = NULL, *pt = NULL;
    size_t rn = 0, n = 0;
    if (!ok) return 0;
    if (!part_path(id, no, path, sizeof(path), n83) || !sg_platform_storage_lock(3000)) return -1;
    int there = sg_cardfile_get(path, sizeof(head_t) + PREVIEW_MAX + PART_MAX + 1 + SG_SEAL_OVERHEAD, &raw, &rn);
    sg_platform_storage_unlock();
    if (there != 1) return there;
    if (rn > SG_SEAL_OVERHEAD && (pt = malloc(rn - SG_SEAL_OVERHEAD)) == NULL) {
        free(raw);
        return -1;
    }
    ok = pt && sg_profile_file_open(n83, raw, rn, pt) == 0;
    free(raw);
    size_t at0 = 0;
    bool no_mem = false;
    if (ok) n = rn - SG_SEAL_OVERHEAD;
    if (ok && no == 0) {
        head_t h;
        ok = n > sizeof(h);
        if (ok) memcpy(&h, pt, sizeof(h));
        ok = ok && h.ver == 1 && h.preview_len <= PREVIEW_MAX && n > sizeof(h) + h.preview_len;
        if (ok) {
            memset(info, 0, sizeof(*info));
            info->kind = (sg_xftp_kind_t)h.kind;
            info->size = h.size;
            info->duration = h.duration;
            info->ttl = h.ttl;
            memcpy(info->name, h.name, sizeof(info->name));
            info->name[sizeof(info->name) - 1] = '\0';
            *preview = NULL;
            *preview_len = 0;
            if (h.preview_len && (*preview = malloc(h.preview_len)) != NULL) {
                memcpy(*preview, pt + sizeof(h), h.preview_len);
                *preview_len = h.preview_len;
            }
            at0 = sizeof(h) + h.preview_len;
        }
    }
    if (ok) {
        *len = n - at0 - 1;
        *text = malloc(*len + 1);
        if (*text) memcpy(*text, pt + at0, *len + 1);
        else no_mem = true;
    }
    if (pt) sodium_memzero(pt, rn - SG_SEAL_OVERHEAD);
    free(pt);
    return no_mem ? -1 : ok;
}

void sg_filewait_done(int contact, const char *msg_id)
{
    list_t *l = malloc(sizeof(*l));
    if (!l || !list_load(l)) {
        free(l);
        return;
    }
    for (int i; (i = at(l, contact, msg_id)) >= 0;) {
        /* the files first: as long as the record names them they are not
         * forgotten; when they do not read, the file waits for nothing */
        files_gone(&l->e[i]);
        drop_at(l, i);
        if (!list_save(l)) break;
    }
    free(l);
}

int sg_filewait_own_files(char (*out)[13], int cap)
{
    list_t *l = malloc(sizeof(*l));
    if (!l || !list_load(l)) {
        free(l);
        return -1;
    }
    int n = 0;
    char path[64];
    for (int i = 0; i < l->n; i++) {
        for (int no = 0; no <= l->e[i].parts && n < cap; no++) {
            if (part_path(l->e[i].id, no, path, sizeof(path), out[n])) n++;
        }
    }
    free(l);
    return n;
}
