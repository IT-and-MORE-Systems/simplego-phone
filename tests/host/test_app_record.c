/**
 * SimpleGo - test_app_record.c
 * The record of the Apps with pages ("ui_apps2", p4_apps_record.h): an old
 * record in a newer firmware, a newer record in this and in the old layout,
 * broken records.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "p4_apps_record.h"

#include <stdio.h>
#include <string.h>

static int ok, failed;

#define CHECK(c) do { if (c) ok++; else { failed++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

/* this firmware knows five; the next one six */
enum { NOW = 5, NEXT = 6 };

static bool order_is(const p4_apps_recx_t *x, int known, const uint8_t *want)
{
    uint8_t o[P4_APPS_REC_MAX];
    p4_apps_rec_order(x, known, o);
    return memcmp(o, want, (size_t)known) == 0;
}

int main(void)
{
    p4_apps_recx_t x;
    const uint8_t three[] = { 2, 0, 1 };

    /* nothing stored: the older record's three first, nothing installed */
    p4_apps_rec_default(&x, NOW, three, 3);
    CHECK(x.n == NOW && x.r.installed == 0 && x.r.active == 0);
    CHECK(order_is(&x, NOW, (const uint8_t[]){ 2, 0, 1, 3, 4 }));
    CHECK(p4_apps_rec_size(&x) == 4 + NOW);     /* the layout of the first firmware */

    /* a broken older order is not taken over */
    p4_apps_rec_default(&x, NOW, (const uint8_t[]){ 2, 2, 1 }, 3);
    CHECK(order_is(&x, NOW, (const uint8_t[]){ 0, 1, 2, 3, 4 }));

    /* a record of this firmware, read by the next: bits and order stay,
     * the new App at the end, not installed */
    const uint8_t now_rec[] = { 1, 0x18, 0x08, 0x00, 4, 0, 3, 1, 2 };
    CHECK(p4_apps_rec_read(&x, now_rec, sizeof(now_rec), NEXT));
    CHECK(x.n == NEXT && x.r.installed == 0x18 && x.r.active == 0x08);
    CHECK(order_is(&x, NEXT, (const uint8_t[]){ 4, 0, 3, 1, 2, 5 }));
    CHECK(p4_apps_rec_size(&x) == 4 + NEXT);

    /* a record of the next firmware, read by this one: what it does not
     * know stays in the record */
    const uint8_t next_rec[] = { 1, 0x38, 0x28, 0x00, 5, 4, 0, 3, 1, 2 };
    CHECK(p4_apps_rec_read(&x, next_rec, sizeof(next_rec), NOW));
    CHECK(x.n == NEXT && x.r.installed == 0x38);
    CHECK(order_is(&x, NOW, (const uint8_t[]){ 4, 0, 3, 1, 2 }));
    CHECK(p4_apps_rec_size(&x) == sizeof(next_rec));
    /* this firmware changes its own bit and the order, the unknown App's
     * bits and place survive */
    x.r.active |= 0x10;
    p4_apps_rec_first(&x, 3);
    CHECK(memcmp(&x.r, (const uint8_t[]){ 1, 0x38, 0x38, 0x00, 3, 5, 4, 0, 1, 2 }, sizeof(next_rec)) == 0);
    p4_apps_rec_first(&x, 7);                   /* not in the order: nothing */
    CHECK(x.r.order[0] == 3);

    /* bits of Apps the writer did not know are dropped */
    const uint8_t high[] = { 1, 0xE8, 0xE0, 0xC0, 0, 1, 2, 3, 4 };
    CHECK(p4_apps_rec_read(&x, high, sizeof(high), NEXT));
    CHECK(x.r.installed == 0x08 && x.r.active == 0 && x.r.required == 0);

    /* broken records change nothing */
    p4_apps_rec_default(&x, NOW, NULL, 0);
    p4_apps_recx_t was = x;
    const uint8_t version[] = { 2, 0, 0, 0, 0, 1, 2, 3, 4 };
    const uint8_t twice[] = { 1, 0, 0, 0, 0, 1, 1, 3, 4 };
    const uint8_t out_of_range[] = { 1, 0, 0, 0, 0, 1, 2, 3, 9 };
    const uint8_t head_only[] = { 1, 0, 0, 0 };
    const uint8_t long_one[13] = { 1, 0, 0, 0, 0, 1, 2, 3, 4, 5, 6, 7, 8 };
    CHECK(!p4_apps_rec_read(&x, version, sizeof(version), NOW));
    CHECK(!p4_apps_rec_read(&x, twice, sizeof(twice), NOW));
    CHECK(!p4_apps_rec_read(&x, out_of_range, sizeof(out_of_range), NOW));
    CHECK(!p4_apps_rec_read(&x, head_only, sizeof(head_only), NOW));
    CHECK(!p4_apps_rec_read(&x, long_one, sizeof(long_one), NOW));
    CHECK(!p4_apps_rec_read(&x, NULL, 9, NOW));
    CHECK(!p4_apps_rec_read(&x, version, 0, NOW));
    CHECK(memcmp(&x, &was, sizeof(x)) == 0);

    printf("test_app_record: %d ok, %d failed\n%s\n", ok, failed, failed ? "FAIL" : "PASS");
    return failed ? 1 : 0;
}
