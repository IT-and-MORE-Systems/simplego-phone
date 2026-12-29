/**
 * SimpleGo - sg_clock.c
 * The Standby clock's places (sg_clock.h), from the drawing's functions
 * clock(), place() and pull().
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "sg_clock.h"

#include <math.h>
#include <string.h>

#define CAP         0.7254f     /* the digits' height in parts of the size */
#define BASE        0.84f       /* the baseline below the top of a row's box */
#define GAP         20          /* between the two rows */
#define SMALL_CY    63.54f      /* the middle of the small row's box */
#define SIDE        11.0f       /* from the middle to each half of the small line */
#define PANEL_DROP  288.0f

static float smooth(float a, float b, float v)
{
    float t = (v - a) / (b - a);
    t = t < 0 ? 0 : t > 1 ? 1 : t;
    return t * t * (3 - 2 * t);
}

/* the glyphs of value at px: their pens, the ink's box (pen 0 at x 0,
 * baseline 0, y down) */
typedef struct {
    int d[2];
    float pen[2];
    float l, r, t, b;
} lay_t;

static bool lay(const sg_glyf_t *f, int value, int px, lay_t *o)
{
    if (!f || !f->upem || value < 0 || value > 99 || px < 8) return false;
    float s = (float)px / f->upem;
    o->d[0] = value / 10;
    o->d[1] = value % 10;
    float pen = 0;
    o->l = 1e9f, o->r = -1e9f, o->t = 1e9f, o->b = -1e9f;
    for (int i = 0; i < 2; i++) {
        const sg_glyf_digit_t *g = &f->digit[o->d[i]];
        o->pen[i] = pen;
        o->l = fminf(o->l, pen + g->x0 * s);
        o->r = fmaxf(o->r, pen + g->x1 * s);
        o->t = fminf(o->t, -g->y1 * s);
        o->b = fmaxf(o->b, -g->y0 * s);
        pen += g->advance * s;
    }
    return o->r > o->l;
}

bool sg_clock_measure(const sg_glyf_t *f, int value, int px, sg_clock_row_t *r)
{
    lay_t o;
    if (!lay(f, value, px, &o)) return false;
    r->ink_l = 1.0f;
    r->ink_w = o.r - o.l;
    r->w = (int)ceilf(o.r - o.l) + 3;
    float top = floorf(o.t) - 1;
    r->h = (int)(ceilf(o.b) + 1 - top);
    r->base = -top;
    return true;
}

bool sg_clock_draw(const sg_glyf_t *f, int value, int px, sg_clock_row_t *r, uint8_t *a8, float *work)
{
    lay_t o;
    if (!lay(f, value, px, &o)) return false;
    float s = (float)px / f->upem;
    for (int i = 0; i < 2; i++) {
        if (!sg_glyf_draw(f, o.d[i], a8, r->w, r->w, r->h, s, r->ink_l - o.l + o.pen[i], r->base, work))
            return false;
    }
    /* centred by what is drawn: a glyph's box also holds its control
     * points, which stand outside the curve */
    int x0 = r->w, x1 = -1;
    for (int y = 0; y < r->h; y++) {
        const uint8_t *row = a8 + (size_t)y * r->w;
        for (int x = 0; x < x0; x++) {
            if (row[x]) x0 = x;
        }
        for (int x = r->w - 1; x > x1; x--) {
            if (row[x]) x1 = x;
        }
    }
    if (x1 < x0) return false;
    r->ink_l = (float)x0;
    r->ink_w = (float)(x1 - x0 + 1);
    return true;
}

void sg_clock_place(float v, int t0, const sg_clock_row_t *hours, const sg_clock_row_t *minutes,
                    sg_clock_place_t *p)
{
    v = v < 0 ? 0 : v > 1 ? 1 : v;
    const float S = SG_CLOCK_SIZE;
    float small = (float)SG_CLOCK_SMALL / SG_CLOCK_SIZE;
    float s = 1 + (small - 1) * v;
    float b1 = t0 + CAP * S, b2 = b1 + CAP * S + GAP;
    float box1 = (b1 - (BASE - 0.5f) * S) * (1 - v) + SMALL_CY * v;     /* the middle of row 1's box */
    float box2 = box1 + (b2 - b1) * s * (1 - smooth(0.56f, 1, v));
    float apart = smooth(0.16f, 0.6f, v);
    const sg_clock_row_t *r[2] = { hours, minutes };
    float box[2] = { box1, box2 };
    p->scale = s;
    for (int i = 0; i < 2; i++) {
        float cx = SG_CLOCK_SCREEN_W / 2.0f + (i ? 1 : -1) * (SIDE + r[i]->ink_w * s / 2) * apart;
        float base = box[i] + (BASE - 0.5f) * S * s;
        p->x[i] = cx - (r[i]->ink_l + r[i]->ink_w / 2) * s;
        p->y[i] = base - r[i]->base * s;
        p->w[i] = r[i]->w * s;
        p->h[i] = r[i]->h * s;
        if (v == 0) {
            /* at rest on whole pixels: the two sides differ by one at most */
            p->x[i] = (float)((SG_CLOCK_SCREEN_W - (int)ceilf(r[i]->ink_w)) / 2 - (int)floorf(r[i]->ink_l));
            p->y[i] = floorf(p->y[i] + 0.5f);
        }
    }
    p->head_opa = 1 - smooth(0, 0.4f, v);
    p->panel_opa = smooth(0.62f, 0.97f, v);
    p->panel_dy = (1 - v) * PANEL_DROP;
    p->colon_opa = smooth(0.7f, 1, v);
}

int sg_clock_date_y(int t0)
{
    return t0 - 62;
}

int sg_clock_line_y(int t0)
{
    return (int)(t0 + 2 * CAP * SG_CLOCK_SIZE + GAP + 30 + 0.5f);
}

/* a frame of the movement scales two large rows: the columns' places are
 * worked out once, and the flat inside and outside of the digits is copied
 * without arithmetic */
#define SCALE_MAX_W     512

#if defined(__GNUC__) && !defined(__clang__)
__attribute__((optimize("O3")))
#endif
void sg_a8_scale(const uint8_t *src, int sw, int sh, uint8_t *dst, int dstride, int dw, int dh, float x0,
                 float y0, float step)
{
    static const uint8_t zero[SCALE_MAX_W + 2];
    static int16_t col[SCALE_MAX_W];
    static uint16_t frac[SCALE_MAX_W];
    if (dw > SCALE_MAX_W || sw > SCALE_MAX_W || dw <= 0 || sw < 2) {
        for (int y = 0; y < dh && dw > 0; y++) memset(dst + (size_t)y * dstride, 0, (size_t)dw);
        return;
    }
    int32_t st = (int32_t)(step * 65536);
    int32_t fx0 = (int32_t)(x0 * 65536), fx = fx0;
    /* the columns where both samples are inside: [xa, xb) */
    int xa = 0, xb = 0;
    bool in = false;
    for (int x = 0; x < dw; x++, fx += st) {
        int ix = fx >> 16;
        col[x] = (int16_t)ix;
        frac[x] = (uint16_t)((fx >> 8) & 0xFF);
        bool ok = ix >= 0 && ix + 1 < sw;
        if (ok && !in) {
            xa = x;
            in = true;
        }
        if (ok) xb = x + 1;
    }
    int32_t fy = (int32_t)(y0 * 65536);
    for (int y = 0; y < dh; y++, fy += st) {
        uint8_t *out = dst + (size_t)y * dstride;
        int iy = fy >> 16;
        uint32_t wy = (fy >> 8) & 0xFF;
        const uint8_t *r0 = iy >= 0 && iy < sh ? src + (size_t)iy * sw : zero;
        const uint8_t *r1 = iy + 1 >= 0 && iy + 1 < sh ? src + (size_t)(iy + 1) * sw : zero;
        if (r0 == zero && r1 == zero) {
            memset(out, 0, (size_t)dw);
            continue;
        }
        /* the two edges: one sample inside, or none */
        for (int x = 0; x < dw; x = x + 1 == xa ? xb : x + 1) {
            if (x >= xa && x < xb) continue;
            int ix = col[x];
            uint32_t wx = frac[x];
            uint32_t a = ix >= 0 && ix < sw ? r0[ix] : 0, c = ix >= 0 && ix < sw ? r1[ix] : 0;
            uint32_t b = ix + 1 >= 0 && ix + 1 < sw ? r0[ix + 1] : 0, d = ix + 1 >= 0 && ix + 1 < sw ? r1[ix + 1] : 0;
            uint32_t top = a * (256 - wx) + b * wx, bot = c * (256 - wx) + d * wx;
            out[x] = (uint8_t)((top * (256 - wy) + bot * wy + 32768) >> 16);
        }
        for (int x = xa; x < xb; x++) {
            int ix = col[x];
            uint32_t a = r0[ix], b = r0[ix + 1], c = r1[ix], d = r1[ix + 1];
            if (a == b && a == c && a == d) {
                out[x] = (uint8_t)a;
                continue;
            }
            uint32_t wx = frac[x];
            uint32_t top = a * (256 - wx) + b * wx, bot = c * (256 - wx) + d * wx;
            out[x] = (uint8_t)((top * (256 - wy) + bot * wy + 32768) >> 16);
        }
    }
}

void sg_a8_half(const uint8_t *src, int sw, int sh, uint8_t *dst)
{
    int dw = (sw + 1) / 2, dh = (sh + 1) / 2;
    for (int y = 0; y < dh; y++) {
        const uint8_t *a = src + (size_t)(2 * y) * sw, *b = 2 * y + 1 < sh ? a + sw : NULL;
        for (int x = 0; x < dw; x++) {
            int x1 = 2 * x + 1 < sw ? 2 * x + 1 : -1;
            uint32_t v = a[2 * x] + (x1 >= 0 ? a[x1] : 0) + (b ? b[2 * x] + (x1 >= 0 ? b[x1] : 0) : 0);
            dst[(size_t)y * dw + x] = (uint8_t)((v + 2) / 4);
        }
    }
}

void sg_clock_values(bool known, int hour, int minute, int *hh, int *mm)
{
    bool ok = known && hour >= 0 && hour < 24 && minute >= 0 && minute < 60;
    *hh = ok ? hour : 0;
    *mm = ok ? minute : 0;
}
