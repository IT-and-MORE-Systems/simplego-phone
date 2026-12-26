/**
 * SimpleGo - ui_app_px.c
 * Apps 18: the P4's pixel engine (PPA) for an App's page (ui_app_px.h)
 *
 * The engine reads and writes the external RAM past the processor's cache.
 * Before a job the target's rows are written back, after it they are dropped
 * from the cache. Both work on whole cache lines: a target's first and last
 * rows that share a line with the rows beside them are done by the
 * processor, so that nothing another task draws there at the same time is
 * lost. Where the App says that it draws alone, the engine does it all.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_app_px.h"

#include <string.h>
#include "driver/ppa.h"
#include "esp_cache.h"
#include "esp_log.h"
#include "esp_memory_utils.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static const char *TAG = "UI_APPPX";

#define PX          3
#define LINE        128         /* a line of the L2 cache */
#define LATER_MAX   6

static ppa_client_handle_t s_blend, s_fill, s_srm;
static SemaphoreHandle_t s_done;            /* one give for each job put off that has ended */
static struct {
    uint8_t *at;
    size_t n;
} s_later[LATER_MAX];                       /* the rows they write */
static int s_later_n;

static bool IRAM_ATTR done_cb(ppa_client_handle_t c, ppa_event_data_t *e, void *user)
{
    (void)c;
    (void)e;
    BaseType_t woken = pdFALSE;
    if (user) xSemaphoreGiveFromISR(s_done, &woken);
    return woken == pdTRUE;
}

static bool client(ppa_client_handle_t *h, ppa_operation_t type)
{
    if (*h) return true;
    ppa_client_config_t c = { .oper_type = type, .max_pending_trans_num = LATER_MAX };
    if (ppa_register_client(&c, h) != ESP_OK) {
        *h = NULL;
        return false;
    }
    const ppa_event_callbacks_t cb = { .on_trans_done = done_cb };
    return ppa_client_register_event_callbacks(*h, &cb) == ESP_OK;
}

static bool ready(void)
{
    if (!s_done) s_done = xSemaphoreCreateCounting(LATER_MAX, 0);
    return s_done && client(&s_blend, PPA_OPERATION_BLEND) && client(&s_fill, PPA_OPERATION_FILL) &&
           client(&s_srm, PPA_OPERATION_SRM);
}

static void drop(uint8_t *at, size_t n)
{
    esp_cache_msync(at, n, ESP_CACHE_MSYNC_FLAG_DIR_M2C);
}

static void wait_all(void)
{
    for (int i = 0; i < s_later_n; i++) xSemaphoreTake(s_done, portMAX_DELAY);
    for (int i = 0; i < s_later_n; i++) drop(s_later[i].at, s_later[i].n);
    s_later_n = 0;
}

void ui_app_px_close(void)
{
    wait_all();
    if (s_blend) ppa_unregister_client(s_blend);
    if (s_fill) ppa_unregister_client(s_fill);
    if (s_srm) ppa_unregister_client(s_srm);
    s_blend = s_fill = s_srm = NULL;
    if (s_done) vSemaphoreDelete(s_done);
    s_done = NULL;
}

/* rows [y, y + h) of the job by the processor */
static void by_hand(const sg_app_pixels_t *j, int y, int h)
{
    const uint8_t c[PX] = { (uint8_t)j->colour, (uint8_t)(j->colour >> 8), (uint8_t)(j->colour >> 16) };
    const unsigned t = j->mix, u = 255u - t;
    for (int k = y; k < y + h; k++) {
        uint8_t *d = (uint8_t *)j->to + ((size_t)(j->to_y + k) * j->to_w + j->to_x) * PX;
        if (!j->from.px) {
            for (int i = 0; i < j->w * PX; i++) d[i] = c[i % PX];
            continue;
        }
        size_t at = ((size_t)(j->y + k) * j->from.w + j->x) * PX;
        const uint8_t *a = (const uint8_t *)j->from.px + at, *b = j->over.px ? (const uint8_t *)j->over.px + at : NULL;
        if (!t) memcpy(d, a, (size_t)j->w * PX);
        else for (int i = 0; i < j->w * PX; i++) d[i] = (uint8_t)((a[i] * u + (b ? b[i] : c[i % PX]) * t + 127u) / 255u);
    }
}

static bool fits(const sg_app_pixels_t *j)
{
    if (!j->to || !j->w || !j->h || !j->to_w || !esp_ptr_external_ram(j->to) || ((uintptr_t)j->to & (LINE - 1))) return false;
    if (((size_t)j->to_w * j->to_h * PX) & (LINE - 1)) return false;
    unsigned s = j->scale16 ? j->scale16 : 16;
    if (j->to_x + j->w * s / 16 > j->to_w || j->to_y + j->h * s / 16 > j->to_h) return false;
    return !j->from.px || (j->x + j->w <= j->from.w && j->y + j->h <= j->from.h);
}

static uint32_t s_jobs;
static int64_t s_us;

void ui_app_px_stats(uint32_t *jobs, uint32_t *us)
{
    *jobs = s_jobs;
    *us = (uint32_t)s_us;
    s_jobs = 0;
    s_us = 0;
}

static bool job(const sg_app_pixels_t *j);

bool ui_app_px(const sg_app_pixels_t *j)
{
    int64_t t0 = esp_timer_get_time();
    bool ok = job(j);
    s_us += esp_timer_get_time() - t0;
    s_jobs += j != NULL;
    return ok;
}

static bool job(const sg_app_pixels_t *j)
{
    if (!j) {
        wait_all();
        return true;
    }
    if (!fits(j) || !ready()) return false;
    const unsigned s = j->scale16 ? j->scale16 : 16;
    const bool scaled = s != 16 && j->from.px;
    const size_t row = (size_t)j->to_w * PX;
    int first = 0, rows = scaled ? (int)(j->h * s / 16) : j->h;
    if (scaled && !j->alone) return false;
    if (!j->alone) {
        while (first < rows && ((j->to_y + first) * row) & (LINE - 1)) first++;
        while (rows > first && ((j->to_y + rows) * row) & (LINE - 1)) rows--;
        if (first) by_hand(j, 0, first);
        if (rows < j->h) by_hand(j, rows, j->h - rows);
        if (rows == first) return true;
    }
    /* whole lines, with what lies beside the job in the first and the last */
    const size_t size = (size_t)j->to_h * row, from = ((j->to_y + first) * row) & ~(size_t)(LINE - 1);
    size_t n = (((j->to_y + rows) * row + LINE - 1) & ~(size_t)(LINE - 1)) - from;
    uint8_t *at = (uint8_t *)j->to + from;
    if (s_later_n == LATER_MAX) wait_all();
    esp_cache_msync(at, n, ESP_CACHE_MSYNC_FLAG_DIR_C2M);
    const ppa_trans_mode_t mode = j->later ? PPA_TRANS_MODE_NON_BLOCKING : PPA_TRANS_MODE_BLOCKING;
    void *const user = j->later ? (void *)1 : NULL;
    esp_err_t err;
    if (!j->from.px) {
        const ppa_fill_oper_config_t c = {
            .out = { .buffer = j->to, .buffer_size = size, .pic_w = j->to_w, .pic_h = j->to_h,
                     .block_offset_x = j->to_x, .block_offset_y = (uint32_t)(j->to_y + first),
                     .fill_cm = PPA_FILL_COLOR_MODE_RGB888 },
            .fill_block_w = j->w, .fill_block_h = (uint32_t)(rows - first),
            .fill_argb_color = { .val = 0xFF000000u | j->colour },
            .mode = mode, .user_data = user,
        };
        err = ppa_do_fill(s_fill, &c);
    } else if (scaled) {
        const ppa_srm_oper_config_t c = {
            .in = { .buffer = j->from.px, .pic_w = j->from.w, .pic_h = j->from.h, .block_w = j->w, .block_h = j->h,
                    .block_offset_x = j->x, .block_offset_y = j->y, .srm_cm = PPA_SRM_COLOR_MODE_RGB888 },
            .out = { .buffer = j->to, .buffer_size = size, .pic_w = j->to_w, .pic_h = j->to_h,
                     .block_offset_x = j->to_x, .block_offset_y = j->to_y, .srm_cm = PPA_SRM_COLOR_MODE_RGB888 },
            .rotation_angle = PPA_SRM_ROTATION_ANGLE_0,
            .scale_x = (float)s / 16.0f, .scale_y = (float)s / 16.0f,
            .mode = mode, .user_data = user,
        };
        err = ppa_do_scale_rotate_mirror(s_srm, &c);
    } else {
        ppa_blend_oper_config_t c = {
            .in_bg = { .buffer = j->from.px, .pic_w = j->from.w, .pic_h = j->from.h, .block_w = j->w,
                       .block_h = (uint32_t)(rows - first), .block_offset_x = j->x,
                       .block_offset_y = (uint32_t)(j->y + first), .blend_cm = PPA_BLEND_COLOR_MODE_RGB888 },
            .bg_alpha_update_mode = PPA_ALPHA_FIX_VALUE, .bg_alpha_fix_val = 0xFF,
            .fg_alpha_update_mode = PPA_ALPHA_FIX_VALUE, .fg_alpha_fix_val = j->mix,
            .out = { .buffer = j->to, .buffer_size = size, .pic_w = j->to_w, .pic_h = j->to_h,
                     .block_offset_x = j->to_x, .block_offset_y = (uint32_t)(j->to_y + first),
                     .blend_cm = PPA_BLEND_COLOR_MODE_RGB888 },
            .mode = mode, .user_data = user,
        };
        if (j->over.px) {
            c.in_fg = c.in_bg;
            c.in_fg.buffer = j->over.px;
        } else {
            /* one colour: the picture itself read as an "A8" one, its alpha is fixed */
            c.in_fg = c.in_bg;
            c.in_fg.blend_cm = PPA_BLEND_COLOR_MODE_A8;
            c.in_fg.pic_w = (uint32_t)j->from.w * PX;
            c.fg_fix_rgb_val.r = (uint8_t)(j->colour >> 16);
            c.fg_fix_rgb_val.g = (uint8_t)(j->colour >> 8);
            c.fg_fix_rgb_val.b = (uint8_t)j->colour;
        }
        err = ppa_do_blend(s_blend, &c);
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "job refused: %s", esp_err_to_name(err));
        return false;
    }
    if (j->later) {
        s_later[s_later_n].at = at;
        s_later[s_later_n++].n = n;
    } else {
        drop(at, n);
    }
    return true;
}
