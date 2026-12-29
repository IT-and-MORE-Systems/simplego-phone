/**
 * SimpleGo - sg_clock.h
 * Phone 40: where the Standby screen's clock stands (the approved drawing,
 * .simplego/briefings/phone-40-assets/page.html). Two rows, hours above
 * minutes, each centred by what is drawn of it; on the way to the PIN the
 * rows become one small line at the top with a colon. Portable C (host
 * test tests/host/test_standby.c).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef SG_CLOCK_H
#define SG_CLOCK_H

#include <stdbool.h>
#include <stdint.h>

#include "sg_glyf.h"

#define SG_CLOCK_SIZE       322         /* font size of the two rows, px */
#define SG_CLOCK_SMALL      68          /* of the line at the top */
#define SG_CLOCK_SCREEN_W   480
#define SG_CLOCK_T0         114         /* the upper edge of the digits */
#define SG_CLOCK_T0_LINE    92          /* with a line below (messages, no time) */
#define SG_CLOCK_COLON_X    236         /* two 8 px dots, at these places */
#define SG_CLOCK_COLON_Y1   47
#define SG_CLOCK_COLON_Y2   69
#define SG_CLOCK_COLON_D    8

/** One row drawn: the A8 image (w x h, stride w) and where its ink and its
 *  baseline are in it */
typedef struct {
    int w, h;
    float ink_l, ink_w;         /* the ink's left edge and width in the image */
    float base;                 /* the baseline, from the image's top */
} sg_clock_row_t;

/** The digits "00".."99" of value at the font size px: the image's size and
 *  places (nothing drawn). false: the font cannot */
bool sg_clock_measure(const sg_glyf_t *f, int value, int px, sg_clock_row_t *r);

/** Draw them into a8 (r->w * r->h bytes, zeroed); work: r->w * r->h floats.
 *  The row's ink is then what was drawn (ink_l, ink_w). */
bool sg_clock_draw(const sg_glyf_t *f, int value, int px, sg_clock_row_t *r, uint8_t *a8, float *work);

/** The place of the rows' images on the screen at v (0: the two large rows,
 *  1: the small line). t0: the upper edge of the digits at v = 0. x, y, the
 *  size of each image there (scale: of the large image). */
typedef struct {
    float scale;
    float x[2], y[2], w[2], h[2];
    float head_opa;             /* date and the line below: 0..1 */
    float panel_opa;            /* the PIN entry */
    float panel_dy;             /* how far below its place it is */
    float colon_opa;
} sg_clock_place_t;

void sg_clock_place(float v, int t0, const sg_clock_row_t *hours, const sg_clock_row_t *minutes,
                    sg_clock_place_t *p);

/** Where the date's and the line's box start at v = 0 */
int sg_clock_date_y(int t0);
int sg_clock_line_y(int t0);

/** An A8 image (sw x sh, stride sw) sampled bilinearly into dst (dw x dh,
 *  stride dstride): dst pixel (x, y) takes the source at (x0 + x * step,
 *  y0 + y * step), pixel centres counted; outside the source is empty */
void sg_a8_scale(const uint8_t *src, int sw, int sh, uint8_t *dst, int dstride, int dw, int dh, float x0,
                 float y0, float step);
/** Half the size of an A8 image (box filter): dst is (sw+1)/2 x (sh+1)/2 */
void sg_a8_half(const uint8_t *src, int sw, int sh, uint8_t *dst);

/** The two values to show: the hour and minute, or 0 and 0 while no time is
 *  known (never a wrong time) */
void sg_clock_values(bool known, int hour, int minute, int *hh, int *mm);

#endif /* SG_CLOCK_H */
