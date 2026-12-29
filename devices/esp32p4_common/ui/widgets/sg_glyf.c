/**
 * SimpleGo - sg_glyf.c
 * TrueType digits into an A8 image (sg_glyf.h). The outline is flattened
 * into lines; each line adds its signed area to an accumulation image, and
 * a running sum along each row gives the coverage (the font-rs method),
 * exact for straight edges and anti-aliased without supersampling.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "sg_glyf.h"

#include <math.h>
#include <string.h>

#define MAX_POINTS  256         /* the clock digits have under 100 */

static uint16_t u16(const uint8_t *p)
{
    return (uint16_t)((p[0] << 8) | p[1]);
}

static int16_t s16(const uint8_t *p)
{
    return (int16_t)u16(p);
}

static uint32_t u32(const uint8_t *p)
{
    return ((uint32_t)u16(p) << 16) | u16(p + 2);
}

/* the table named tag; *len its length; NULL: none, or beyond the end */
static const uint8_t *table(const uint8_t *d, size_t size, const char *tag, uint32_t *len)
{
    if (size < 12) return NULL;
    uint16_t n = u16(d + 4);
    for (uint16_t i = 0; i < n; i++) {
        size_t r = 12 + 16u * i;
        if (r + 16 > size) return NULL;
        if (memcmp(d + r, tag, 4) != 0) continue;
        uint32_t off = u32(d + r + 8), l = u32(d + r + 12);
        if (off > size || l > size - off) return NULL;
        *len = l;
        return d + off;
    }
    return NULL;
}

/* the glyph of a character by a format 4 subtable */
static int glyph_of(const uint8_t *cmap, uint32_t len, uint16_t ch)
{
    if (len < 4) return 0;
    uint16_t n = u16(cmap + 2);
    for (uint16_t i = 0; i < n && 4u + 8u * i + 8 <= len; i++) {
        uint16_t plat = u16(cmap + 4 + 8 * i);
        uint32_t off = u32(cmap + 4 + 8 * i + 4);
        if ((plat != 3 && plat != 0) || off + 14 > len || u16(cmap + off) != 4) continue;
        const uint8_t *s = cmap + off;
        uint32_t slen = len - off;
        uint16_t segs = (uint16_t)(u16(s + 6) / 2);
        if (16u + 8u * segs > slen) continue;
        const uint8_t *end = s + 14, *start = end + 2 * segs + 2, *delta = start + 2 * segs,
                      *range = delta + 2 * segs;
        for (uint16_t k = 0; k < segs; k++) {
            if (ch > u16(end + 2 * k)) continue;
            if (ch < u16(start + 2 * k)) return 0;
            uint16_t ro = u16(range + 2 * k);
            if (!ro) return (uint16_t)(ch + u16(delta + 2 * k));
            const uint8_t *g = range + 2 * k + ro + 2 * (ch - u16(start + 2 * k));
            if (g + 2 > s + slen) return 0;
            uint16_t v = u16(g);
            return v ? (uint16_t)(v + u16(delta + 2 * k)) : 0;
        }
    }
    return 0;
}

bool sg_glyf_open(sg_glyf_t *f, const uint8_t *data, size_t size)
{
    memset(f, 0, sizeof(*f));
    uint32_t hl, ml, hhl, hml, ll, gl, cl;
    const uint8_t *head = table(data, size, "head", &hl), *maxp = table(data, size, "maxp", &ml),
                  *hhea = table(data, size, "hhea", &hhl), *hmtx = table(data, size, "hmtx", &hml),
                  *loca = table(data, size, "loca", &ll), *glyf = table(data, size, "glyf", &gl),
                  *cmap = table(data, size, "cmap", &cl);
    if (!head || !maxp || !hhea || !hmtx || !loca || !glyf || !cmap || hl < 54 || ml < 6 || hhl < 36) return false;
    f->data = data;
    f->size = size;
    f->upem = u16(head + 18);
    f->ascender = s16(hhea + 4);
    f->descender = s16(hhea + 6);
    if (!f->upem) return false;
    bool longloca = s16(head + 50) != 0;
    uint16_t glyphs = u16(maxp + 4), metrics = u16(hhea + 34);
    if (!metrics) return false;
    for (int d = 0; d < 10; d++) {
        int g = glyph_of(cmap, cl, (uint16_t)('0' + d));
        if (g <= 0 || g >= glyphs) return false;
        uint32_t a, b;
        if (longloca) {
            if (4u * (g + 2) > ll) return false;
            a = u32(loca + 4 * g);
            b = u32(loca + 4 * g + 4);
        } else {
            if (2u * (g + 2) > ll) return false;
            a = 2u * u16(loca + 2 * g);
            b = 2u * u16(loca + 2 * g + 2);
        }
        if (b <= a || b > gl || b - a < 10) return false;
        uint32_t m = g < metrics ? (uint32_t)g : (uint32_t)metrics - 1;
        if (4u * m + 4 > hml) return false;
        sg_glyf_digit_t *x = &f->digit[d];
        x->glyf = (uint32_t)(glyf - data) + a;
        x->len = b - a;
        x->advance = u16(hmtx + 4 * m);
        x->x0 = s16(glyf + a + 2);
        x->y0 = s16(glyf + a + 4);
        x->x1 = s16(glyf + a + 6);
        x->y1 = s16(glyf + a + 8);
        if (s16(glyf + a) <= 0) return false;       /* composite glyphs are not read */
    }
    return true;
}

/* ---- the rasterizer ---- */

typedef struct {
    float *acc;
    int w, h;
} rast_t;

/* a line from (x0, y0) to (x1, y1), in image pixels, y down */
static void line(rast_t *r, float x0, float y0, float x1, float y1)
{
    if (y0 == y1) return;
    float dir = 1.0f;
    if (y0 > y1) {
        float t = x0;
        x0 = x1, x1 = t;
        t = y0;
        y0 = y1, y1 = t;
        dir = -1.0f;
    }
    float dxdy = (x1 - x0) / (y1 - y0);
    float x = x0;
    if (y0 < 0) x -= y0 * dxdy;
    int ya = y0 < 0 ? 0 : (int)y0;
    int yb = (int)ceilf(y1);
    if (yb > r->h) yb = r->h;
    for (int y = ya; y < yb; y++) {
        float *row = r->acc + (size_t)y * r->w;
        float dy = fminf((float)(y + 1), y1) - fmaxf((float)y, y0);
        float xn = x + dxdy * dy;
        float d = dy * dir;
        float a = x < xn ? x : xn, b = x < xn ? xn : x;
        /* cut at the image's sides: what is left of it counts in column 0 */
        if (a < 0) a = 0;
        if (b < 0) b = 0;
        if (a > r->w - 1) a = (float)(r->w - 1);
        if (b > r->w - 1) b = (float)(r->w - 1);
        float af = floorf(a);
        int ai = (int)af;
        int bi = (int)ceilf(b);
        if (bi <= ai + 1) {
            float mf = 0.5f * (a + b) - af;
            row[ai] += d * (1.0f - mf);
            if (ai + 1 < r->w) row[ai + 1] += d * mf;
        } else {
            float s = 1.0f / (b - a);
            float x0f = a - af;
            float a0 = 0.5f * s * (1.0f - x0f) * (1.0f - x0f);
            float x1f = b - (float)bi + 1.0f;
            float am = 0.5f * s * x1f * x1f;
            row[ai] += d * a0;
            if (bi == ai + 2) {
                row[ai + 1] += d * (1.0f - a0 - am);
            } else {
                float a1 = s * (1.5f - x0f);
                row[ai + 1] += d * (a1 - a0);
                for (int xi = ai + 2; xi < bi - 1; xi++) row[xi] += d * s;
                float a2 = a1 + (float)(bi - ai - 3) * s;
                row[bi - 1] += d * (1.0f - a2 - am);
            }
            if (bi < r->w) row[bi] += d * am;
        }
        x = xn;
    }
}

static void quad(rast_t *r, float x0, float y0, float cx, float cy, float x1, float y1)
{
    float dx = x0 - 2 * cx + x1, dy = y0 - 2 * cy + y1;
    float dev = dx * dx + dy * dy;
    int n = 1;
    if (dev > 0.05f) n = 1 + (int)sqrtf(sqrtf(3.0f * dev));
    if (n > 32) n = 32;
    float px = x0, py = y0;
    for (int i = 1; i <= n; i++) {
        float t = (float)i / n, u = 1 - t;
        float qx = u * u * x0 + 2 * u * t * cx + t * t * x1;
        float qy = u * u * y0 + 2 * u * t * cy + t * t * y1;
        line(r, px, py, qx, qy);
        px = qx;
        py = qy;
    }
}

typedef struct {
    float x, y;
    bool on;
} pt_t;

/* one contour: on-curve points and the control points between them (two
 * control points in a row have an on-curve point halfway) */
static void contour(rast_t *r, const pt_t *p, int n)
{
    if (n < 2) return;
    int first = -1;
    for (int i = 0; i < n && first < 0; i++) {
        if (p[i].on) first = i;
    }
    float sx, sy;
    int i0;
    if (first >= 0) {
        sx = p[first].x, sy = p[first].y;
        i0 = first + 1;
    } else {
        sx = (p[0].x + p[n - 1].x) / 2, sy = (p[0].y + p[n - 1].y) / 2;
        i0 = 0;
    }
    float cx = sx, cy = sy, qx = 0, qy = 0;
    bool ctrl = false;
    int count = first >= 0 ? n - 1 : n;
    for (int k = 0; k < count; k++) {
        const pt_t *q = &p[(i0 + k) % n];
        if (q->on) {
            if (ctrl) quad(r, cx, cy, qx, qy, q->x, q->y);
            else line(r, cx, cy, q->x, q->y);
            cx = q->x, cy = q->y;
            ctrl = false;
        } else {
            if (ctrl) {
                float mx = (qx + q->x) / 2, my = (qy + q->y) / 2;
                quad(r, cx, cy, qx, qy, mx, my);
                cx = mx, cy = my;
            }
            qx = q->x, qy = q->y;
            ctrl = true;
        }
    }
    if (ctrl) quad(r, cx, cy, qx, qy, sx, sy);
    else line(r, cx, cy, sx, sy);
}

bool sg_glyf_draw(const sg_glyf_t *f, int d, uint8_t *dst, int stride, int w, int h, float scale, float x,
                  float baseline, float *work)
{
    if (!f || d < 0 || d > 9 || !dst || !work || w < 2 || h < 1) return false;
    const sg_glyf_digit_t *g = &f->digit[d];
    const uint8_t *p = f->data + g->glyf, *end = p + g->len;
    int nc = s16(p);
    if (nc <= 0 || nc > 16 || p + 10 + 2 * nc + 2 > end) return false;
    const uint8_t *ends = p + 10;
    int np = u16(ends + 2 * (nc - 1)) + 1;
    if (np > MAX_POINTS) return false;
    const uint8_t *q = ends + 2 * nc;
    uint16_t il = u16(q);
    q += 2 + il;
    /* one drawer at a time (the UI task): kept off its stack */
    static uint8_t flags[MAX_POINTS];
    static pt_t pts[MAX_POINTS];
    for (int i = 0; i < np;) {
        if (q >= end) return false;
        uint8_t fl = *q++;
        flags[i++] = fl;
        if (fl & 8) {
            if (q >= end) return false;
            int rep = *q++;
            while (rep-- && i < np) flags[i++] = fl;
        }
    }
    int v = 0;
    for (int i = 0; i < np; i++) {
        uint8_t fl = flags[i];
        if (fl & 2) {
            if (q >= end) return false;
            v += (fl & 16) ? *q : -(int)*q;
            q++;
        } else if (!(fl & 16)) {
            if (q + 2 > end) return false;
            v += s16(q);
            q += 2;
        }
        pts[i].x = x + v * scale;
        pts[i].on = fl & 1;
    }
    v = 0;
    for (int i = 0; i < np; i++) {
        uint8_t fl = flags[i];
        if (fl & 4) {
            if (q >= end) return false;
            v += (fl & 32) ? *q : -(int)*q;
            q++;
        } else if (!(fl & 32)) {
            if (q + 2 > end) return false;
            v += s16(q);
            q += 2;
        }
        pts[i].y = baseline - v * scale;
    }
    /* only the glyph's columns and rows are accumulated */
    int bx0 = (int)floorf(x + g->x0 * scale) - 1, bx1 = (int)ceilf(x + g->x1 * scale) + 2;
    int by0 = (int)floorf(baseline - g->y1 * scale) - 1, by1 = (int)ceilf(baseline - g->y0 * scale) + 1;
    if (bx0 < 0) bx0 = 0;
    if (by0 < 0) by0 = 0;
    if (bx1 > w) bx1 = w;
    if (by1 > h) by1 = h;
    if (bx1 - bx0 < 2 || by1 <= by0) return true;       /* wholly outside */
    rast_t r = { work, bx1 - bx0, by1 - by0 };
    memset(work, 0, sizeof(float) * (size_t)r.w * r.h);
    for (int i = 0; i < np; i++) {
        pts[i].x -= bx0;
        pts[i].y -= by0;
    }
    int start = 0;
    for (int c = 0; c < nc; c++) {
        int last = u16(ends + 2 * c);
        if (last < start || last >= np) return false;
        contour(&r, pts + start, last - start + 1);
        start = last + 1;
    }
    for (int y = 0; y < r.h; y++) {
        float sum = 0;
        const float *row = work + (size_t)y * r.w;
        uint8_t *out = dst + (size_t)(y + by0) * stride + bx0;
        for (int c = 0; c < r.w; c++) {
            sum += row[c];
            float a = fabsf(sum);
            int c8 = a >= 1.0f ? 255 : (int)(a * 255.0f + 0.5f);
            if (c8 > out[c]) out[c] = (uint8_t)c8;
        }
    }
    return true;
}
