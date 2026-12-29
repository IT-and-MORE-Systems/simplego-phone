/**
 * SimpleGo - test_standby.c
 * Phone 40: the Standby clock (ui/widgets/sg_clock.h): every hour and every
 * minute in the three weights stands in the middle (the two side margins of
 * the drawn pixels differ by one at most), nothing is cut, the two rows
 * never lie over each other on the way to the PIN, and no time shows as
 * 00 00.
 *
 *   test_standby FONT_DIR      (devices/esp32p4_common/ui/fonts/clock)
 *
 * SPDX-License-Identifier: AGPL-3.0
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sg_clock.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); \
    printf(__VA_ARGS__); printf("\n"); } } while (0)

static uint8_t *load(const char *path, size_t *n)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *d = malloc(len > 0 ? (size_t)len : 1);
    *n = d ? fread(d, 1, (size_t)len, f) : 0;
    fclose(f);
    return d;
}

/* the first and last column and row with any pixel */
static void ink(const uint8_t *a, int w, int h, int *l, int *r, int *t, int *b)
{
    *l = w, *r = -1, *t = h, *b = -1;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            if (!a[y * w + x]) continue;
            if (x < *l) *l = x;
            if (x > *r) *r = x;
            if (y < *t) *t = y;
            if (y > *b) *b = y;
        }
    }
}

static void centred(const sg_glyf_t *f, const char *name)
{
    sg_clock_row_t widest = { 0 }, row;
    int worst = 0;
    for (int v = 0; v < 60; v++) {
        CHECK(sg_clock_measure(f, v, SG_CLOCK_SIZE, &row), "%s: measure %d", name, v);
        uint8_t *a = calloc((size_t)row.w * row.h, 1);
        float *work = malloc(sizeof(float) * (size_t)row.w * row.h);
        CHECK(a && work && sg_clock_draw(f, v, SG_CLOCK_SIZE, &row, a, work), "%s: draw %d", name, v);
        int l, r, t, b;
        ink(a, row.w, row.h, &l, &r, &t, &b);
        CHECK(l == (int)row.ink_l && r - l + 1 == (int)row.ink_w, "%s: %02d ink %.0f +%.0f, drawn %d..%d", name, v,
              row.ink_l, row.ink_w, l, r);
        CHECK(r >= 0, "%s: %02d drew nothing", name, v);
        CHECK(l > 0 && t > 0 && r < row.w - 1 && b < row.h - 1, "%s: %02d cut (%d..%d x %d..%d of %d x %d)",
              name, v, l, r, t, b, row.w, row.h);
        /* the place at rest, the same row as hours (values 0..23) and minutes */
        sg_clock_place_t p;
        sg_clock_place(0, SG_CLOCK_T0, &row, &row, &p);
        int left = (int)lroundf(p.x[0]) + l;
        int right = SG_CLOCK_SCREEN_W - ((int)lroundf(p.x[0]) + r + 1);
        CHECK(fabsf(p.x[0] - lroundf(p.x[0])) < 0.01f, "%s: %02d not on a whole pixel", name, v);
        CHECK(abs(left - right) <= 1, "%s: %02d off centre: %d and %d", name, v, left, right);
        CHECK(left >= 0 && right >= 0, "%s: %02d wider than the screen", name, v);
        if (abs(left - right) > worst) worst = abs(left - right);
        if (row.ink_w > widest.ink_w) widest = row;
        free(a);
        free(work);
    }
    printf("%s: 00..59 centred, margins differ by %d px at most; widest ink %.1f px\n", name, worst,
           widest.ink_w);
    /* the way to the PIN with the widest values: never over each other */
    for (int i = 0; i <= 200; i++) {
        float v = i / 200.0f;
        sg_clock_place_t p;
        sg_clock_place(v, SG_CLOCK_T0_LINE, &widest, &widest, &p);
        float s = p.scale;
        float l0 = p.x[0] + widest.ink_l * s, r0 = l0 + widest.ink_w * s;
        float l1 = p.x[1] + widest.ink_l * s, r1 = l1 + widest.ink_w * s;
        /* the digits' own height in the image: 1 px margin above and below */
        float t0 = p.y[0] + s, b0 = p.y[0] + p.h[0] - s;
        float t1 = p.y[1] + s, b1 = p.y[1] + p.h[1] - s;
        bool apart = r0 <= l1 || r1 <= l0 || b0 <= t1 || b1 <= t0;
        CHECK(apart, "%s: the rows overlap at v %.3f", name, v);
        CHECK(l0 >= -0.5f && r1 <= SG_CLOCK_SCREEN_W + 0.5f, "%s: off the screen at v %.3f", name, v);
    }
    sg_clock_place_t p;
    sg_clock_place(1, SG_CLOCK_T0, &widest, &widest, &p);
    CHECK(fabsf(p.scale - (float)SG_CLOCK_SMALL / SG_CLOCK_SIZE) < 1e-5f, "small size");
    float right0 = p.x[0] + (widest.ink_l + widest.ink_w) * p.scale, left1 = p.x[1] + widest.ink_l * p.scale;
    CHECK(right0 < SG_CLOCK_COLON_X && left1 > SG_CLOCK_COLON_X + SG_CLOCK_COLON_D, "%s: the colon is covered", name);
    CHECK(p.colon_opa == 1 && p.head_opa == 0 && p.panel_opa == 1 && p.panel_dy == 0, "%s: the end", name);
}

int main(int argc, char **argv)
{
    const char *dir = argc > 1 ? argv[1] : "../../devices/esp32p4_common/ui/fonts/clock";
    static const char *const file[] = { "clock_fine.ttf", "clock_medium.ttf", "clock_bold.ttf" };
    for (int i = 0; i < 3; i++) {
        char path[512];
        snprintf(path, sizeof(path), "%s/%s", dir, file[i]);
        size_t n = 0;
        uint8_t *d = load(path, &n);
        sg_glyf_t f;
        CHECK(d && sg_glyf_open(&f, d, n), "%s: not readable", path);
        if (d && f.upem) centred(&f, file[i]);
        /* a cut file is refused, never read past its end */
        for (size_t cut = 0; d && cut < n; cut += 97) {
            uint8_t *c = malloc(cut ? cut : 1);
            memcpy(c, d, cut);
            sg_glyf_t g;
            if (sg_glyf_open(&g, c, cut)) {
                sg_clock_row_t row;
                if (sg_clock_measure(&g, 88, 64, &row)) {
                    uint8_t *a = calloc((size_t)row.w * row.h, 1);
                    float *work = malloc(sizeof(float) * (size_t)row.w * row.h);
                    sg_clock_draw(&g, 88, 64, &row, a, work);
                    free(a);
                    free(work);
                }
            }
            free(c);
        }
        free(d);
    }
    int hh = -1, mm = -1;
    sg_clock_values(false, 13, 37, &hh, &mm);
    CHECK(hh == 0 && mm == 0, "no time shows %d %d", hh, mm);
    sg_clock_values(true, 13, 37, &hh, &mm);
    CHECK(hh == 13 && mm == 37, "the time shows %d %d", hh, mm);
    sg_clock_values(true, 24, 0, &hh, &mm);
    CHECK(hh == 0 && mm == 0, "no 24th hour");
    /* the scaler of the movement: at 1:1 a copy, outside empty; a half */
    static const uint8_t src[6] = { 10, 20, 30, 40, 50, 60 };
    uint8_t out[12];
    sg_a8_scale(src, 3, 2, out, 4, 4, 3, 0, 0, 1);
    static const uint8_t want[12] = { 10, 20, 30, 0, 40, 50, 60, 0, 0, 0, 0, 0 };
    CHECK(memcmp(out, want, sizeof(want)) == 0, "scale 1:1");
    uint8_t half[4];
    sg_a8_half(src, 3, 2, half);
    CHECK(half[0] == 30 && half[1] == 23, "half: %d %d", half[0], half[1]);
    printf("%s (%d failure(s))\n", fails ? "FAILED" : "ok", fails);
    return fails != 0;
}
