/**
 * SimpleGo - sg_glyf.h
 * Phone 40: the digits of a TrueType font drawn into an A8 image (the
 * Standby clock). Only what the three clock fonts need: simple glyphs of
 * the digits 0 to 9, their boxes and advances. Portable C (host test
 * tests/host/test_standby.c).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef SG_GLYF_H
#define SG_GLYF_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint32_t glyf, len;         /* the glyph's data in the font */
    uint16_t advance;           /* font units */
    int16_t x0, y0, x1, y1;     /* its box, font units, y up */
} sg_glyf_digit_t;

typedef struct {
    const uint8_t *data;
    size_t size;
    uint16_t upem;
    int16_t ascender, descender;
    sg_glyf_digit_t digit[10];
} sg_glyf_t;

/** The digits of the font in data (kept). false: not a font this reads. */
bool sg_glyf_open(sg_glyf_t *f, const uint8_t *data, size_t size);

/** Draw digit d (0..9) into the A8 image dst (w x h, stride bytes per row):
 *  scale pixels per font unit, the pen at (x, baseline). Coverage is taken
 *  with max, so digits may share an image. work: w * h floats, any content.
 *  Pixels outside the image are cut. false: the glyph is not readable. */
bool sg_glyf_draw(const sg_glyf_t *f, int d, uint8_t *dst, int stride, int w, int h, float scale, float x,
                  float baseline, float *work);

#endif /* SG_GLYF_H */
