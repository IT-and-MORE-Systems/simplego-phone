/**
 * SimpleGo - sg_app_store.h
 * Apps 19: an App's sealed records by name, in the open profile.
 *
 * A record is small (SG_APP_STORE_SMALL: keys, in the profile's NVS) or large
 * (on the memory card). Which one it is, is said at the first save and stays.
 *
 * Three answers when one is loaded, and they are not the same: it is there;
 * there never was one; it is there and cannot be read now (no card, another
 * card, a damaged file). The last two are told apart by a list in the NVS
 * that says which records exist and which version of each is the last. So a
 * missing or older card never looks like a fresh start.
 *
 * Saving: a large record is written whole into the one of its two files that
 * is not in use, and is on the card before the list names it. Then the other
 * file is made unreadable (after a cut: at the next load). Whenever the power
 * goes, the old record or the new one is there. What is stored shows its length only to the next 4 KB (small:
 * as every record of the profile, sg_rec_form.h), and no name.
 *
 * Any task; the calls run one after the other. A card takes some ten
 * milliseconds for a save, longer when it hesitates.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef SG_APP_STORE_H
#define SG_APP_STORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SG_APP_STORE_MAX        16384   /* bytes of a large record */
#define SG_APP_STORE_SMALL_MAX  1200
#define SG_APP_STORE_RECORDS    32      /* all Apps of a profile together */

typedef enum {
    SG_APP_STORE_OK = 0,
    SG_APP_STORE_NONE = 1,          /* there never was such a record (or the App was removed) */
    SG_APP_STORE_LONG = 2,          /* it is longer than cap; buf has its first cap bytes */
    SG_APP_STORE_NOT_NOW = -1,      /* there, and not readable now; a save: not done, the old one is there */
    SG_APP_STORE_ARG = -2,
} sg_app_store_res_t;

typedef enum { SG_APP_STORE_LARGE = 0, SG_APP_STORE_SMALL } sg_app_store_kind_t;

int sg_app_store_load(const char *app_id, const char *name, uint8_t *buf, size_t cap, size_t *len);

/** Returns when the record is on its medium. buf has been read to its end
 *  before this waits for anything. */
int sg_app_store_save(const char *app_id, const char *name, const uint8_t *buf, size_t len, sg_app_store_kind_t kind);

/** Every record of the App is destroyed. NOT_NOW: one was not, or the card is
 *  not there; ask again, nothing is called done that is not. */
int sg_app_store_wipe(const char *app_id);

/* ---- the user's signing identity ----
 *
 * An Ed25519 key of the open profile with which an App signs what the user
 * publishes (Moneypenny: the list of files, so that whoever gets them can
 * check that they are the user's). It is made when it is first asked for, is
 * sealed like every record of the profile, belongs to no contact and no
 * chat, and is used for nothing else. It is the profile's, not an App's: it
 * stays when the App is removed and goes with the profile. 0, or -1: not now. */
int sg_app_identity(uint8_t pk[32]);
int sg_app_identity_sign(const uint8_t *msg, size_t n, uint8_t sig[64]);

#ifdef __cplusplus
}
#endif

#endif /* SG_APP_STORE_H */
