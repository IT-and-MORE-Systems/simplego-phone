/**
 * SimpleGo - p4_apps_record.c
 * The record "ui_apps2" (p4_apps_record.h)
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "p4_apps_record.h"

#include <string.h>

#define HEAD    offsetof(p4_apps_rec_t, order)

/* order[0 .. n-1] holds each of 0 .. n-1 once */
static bool permutation(const uint8_t *order, int n)
{
    unsigned seen = 0;
    for (int i = 0; i < n; i++) {
        if (order[i] >= n || (seen & (1u << order[i]))) return false;
        seen |= 1u << order[i];
    }
    return true;
}

static void append(p4_apps_recx_t *x, int known)
{
    /* what x holds is a permutation of 0 .. x->n-1: the Apps after it */
    for (int a = x->n; a < known; a++) x->r.order[x->n++] = (uint8_t)a;
}

void p4_apps_rec_default(p4_apps_recx_t *x, int known, const uint8_t *first, int n_first)
{
    memset(x, 0, sizeof(*x));
    x->r.version = P4_APPS_REC_VERSION;
    if (first && n_first > 0 && n_first <= known && permutation(first, n_first)) {
        memcpy(x->r.order, first, (size_t)n_first);
        x->n = (uint8_t)n_first;
    }
    append(x, known);
}

bool p4_apps_rec_read(p4_apps_recx_t *x, const void *buf, size_t len, int known)
{
    p4_apps_rec_t r = {0};
    if (!buf || len <= HEAD || len > sizeof(r) || known < 1 || known > P4_APPS_REC_MAX) return false;
    memcpy(&r, buf, len);
    int n = (int)(len - HEAD);
    if (r.version != P4_APPS_REC_VERSION || !permutation(r.order, n)) return false;
    /* bits of Apps the writer did not know mean nothing */
    uint8_t had = (uint8_t)((1u << n) - 1);
    r.installed &= had;
    r.active &= had;
    r.required &= had;
    x->r = r;
    x->n = (uint8_t)n;
    append(x, known);
    return true;
}

size_t p4_apps_rec_size(const p4_apps_recx_t *x)
{
    return HEAD + x->n;
}

void p4_apps_rec_first(p4_apps_recx_t *x, uint8_t app)
{
    int k = -1;
    for (int i = 0; i < x->n; i++) {
        if (x->r.order[i] == app) k = i;
    }
    if (k < 0) return;
    for (int i = k; i > 0; i--) x->r.order[i] = x->r.order[i - 1];
    x->r.order[0] = app;
}

void p4_apps_rec_order(const p4_apps_recx_t *x, int known, uint8_t *out)
{
    int n = 0;
    for (int i = 0; i < x->n && n < known; i++) {
        if (x->r.order[i] < known) out[n++] = x->r.order[i];
    }
}
