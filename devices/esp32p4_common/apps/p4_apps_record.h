/**
 * SimpleGo - p4_apps_record.h
 * The record "ui_apps2": which Apps with pages are installed and active, and
 * the order of all Apps on the Apps page. It has to survive the next App:
 * a firmware with more Apps reads a shorter record and puts the new ones at
 * the end; a firmware with fewer keeps what it does not know, so the newer
 * one finds it again. No ESP-IDF code: the host tests build it.
 *
 * Stored: version, installed, active, required (a bit per App), then one
 * byte per App the writer knew: the order, a permutation of 0 .. n-1.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef P4_APPS_RECORD_H
#define P4_APPS_RECORD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** The most Apps the three bit fields hold */
#define P4_APPS_REC_MAX     8
#define P4_APPS_REC_VERSION 1

typedef struct {
    uint8_t version;
    uint8_t installed;
    uint8_t active;
    uint8_t required;
    uint8_t order[P4_APPS_REC_MAX];
} p4_apps_rec_t;

/** Entries of order[] in use: the Apps this firmware and the writer know */
typedef struct {
    p4_apps_rec_t r;
    uint8_t n;
} p4_apps_recx_t;

/** A record of a firmware that knows `known` Apps: nothing installed; the
 *  first n_first entries of the order from `first` (the older record of the
 *  first Apps), the others after them. */
void p4_apps_rec_default(p4_apps_recx_t *x, int known, const uint8_t *first, int n_first);

/** Read a stored record of len bytes. False (x unchanged): broken, or not a
 *  record this firmware reads. */
bool p4_apps_rec_read(p4_apps_recx_t *x, const void *buf, size_t len, int known);

/** Bytes to store: x->r, this many of them */
size_t p4_apps_rec_size(const p4_apps_recx_t *x);

/** App to the top of the order (nothing if it is not in it) */
void p4_apps_rec_first(p4_apps_recx_t *x, uint8_t app);

/** The order without the Apps this firmware does not know: `known` entries */
void p4_apps_rec_order(const p4_apps_recx_t *x, int known, uint8_t *out);

#endif /* P4_APPS_RECORD_H */
