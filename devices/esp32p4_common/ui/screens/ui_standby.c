/**
 * SimpleGo - ui_standby.c
 * The Standby screen (ui_standby.h), from the approved drawing
 * (.simplego/briefings/phone-40-assets/page.html).
 *
 * The clock's digits are drawn from Google Sans Flex (sg_glyf.c) into A8
 * images in PSRAM whenever the minute, the weight or the known time changes
 * (a 1 s timer, so a lock finds them ready): the two large rows with their
 * halves and quarters for the way to the PIN, and the two small ones of the
 * PIN page.
 *
 * The way to the PIN page follows the finger: its frames are composed by
 * the PPA (ui_nav_move) from pictures of the parts (the date and the line,
 * the PIN page, GO) and the rows scaled on the CPU. At rest the screen is
 * plain LVGL objects.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_standby.h"
#include "ui_screens.h"
#include "ui_nav.h"
#include "ui_main.h"
#include "widgets/ui_go.h"
#include "widgets/sg_clock.h"
#include "p4_board.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "esp_cache.h"
#include "nvs.h"
#include "misc/cache/instance/lv_image_cache.h"
#include "core/lv_obj_draw_private.h"       /* lv_obj_get_ext_draw_size */

static const char *TAG = "UI_STANDBY";

#define NVS_NS          "p4ui"
#define C_GROUND        0x0A0A0B
#define C_HOURS         0xF5E3AC
#define C_MINUTES       0xD4AF37
#define C_WHITE         0xF2F2F2
#define C_NO_TIME       0x262115
#define C_PILL          0x1D1A12
#define C_PILL_TEXT     0xF5E3AC
#define C_GOLD          0xD4AF37
#define PANEL_Y         136             /* the PIN page: line, dots, keys */
#define PANEL_H         (UI_H - 92 - PANEL_Y)
#define GO_D            66
#define GO_X            ((UI_W - GO_D) / 2)
#define GO_Y            (UI_H - 92 + 13)        /* GO's usual place */
#define DRAG_SLOP       6
#define PULL_PX         300             /* the finger's way for the whole page */
#define GLIDE_IN_MS     640
#define GLIDE_OUT_MS    420
#define OPEN_PX         120             /* pulled so far it opens */

/* ======================================================================
 * the settings
 * ====================================================================*/

static struct {
    bool loaded;
    uint8_t weight, colour, waiting;
} s_pref = { false, UI_CLK_MEDIUM, UI_CLK_GOLD, 1 };

static void prefs_load(void)
{
    if (s_pref.loaded) return;
    s_pref.loaded = true;
    nvs_handle_t h;
    uint8_t v;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) return;
    if (nvs_get_u8(h, "clk_w", &v) == ESP_OK && v < UI_CLK_WEIGHTS) s_pref.weight = v;
    if (nvs_get_u8(h, "clk_c", &v) == ESP_OK && v < UI_CLK_COLOURS) s_pref.colour = v;
    if (nvs_get_u8(h, "wait_msg", &v) == ESP_OK) s_pref.waiting = v ? 1 : 0;
    nvs_close(h);
}

static void pref_store(const char *key, uint8_t v)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_u8(h, key, v);
    nvs_commit(h);
    nvs_close(h);
    ESP_LOGI(TAG, "setting %s: %u", key, v);  // log-ok: a setting's name and number
}

ui_clk_weight_t ui_standby_weight(void)
{
    prefs_load();
    return (ui_clk_weight_t)s_pref.weight;
}

ui_clk_colour_t ui_standby_colour(void)
{
    prefs_load();
    return (ui_clk_colour_t)s_pref.colour;
}

bool ui_standby_waiting(void)
{
    prefs_load();
    return s_pref.waiting != 0;
}

void ui_standby_weight_set(ui_clk_weight_t w)
{
    prefs_load();
    if (w >= UI_CLK_WEIGHTS || w == s_pref.weight) return;
    s_pref.weight = (uint8_t)w;
    pref_store("clk_w", (uint8_t)w);
}

void ui_standby_colour_set(ui_clk_colour_t c)
{
    prefs_load();
    if (c >= UI_CLK_COLOURS || c == s_pref.colour) return;
    s_pref.colour = (uint8_t)c;
    pref_store("clk_c", (uint8_t)c);
}

void ui_standby_waiting_set(bool on)
{
    prefs_load();
    if ((s_pref.waiting != 0) == on) return;
    s_pref.waiting = on ? 1 : 0;
    pref_store("wait_msg", s_pref.waiting);
}

static uint32_t colour_of(ui_clk_colour_t c, int row)
{
    if (c == UI_CLK_WHITE) return C_WHITE;
    return c == UI_CLK_IVORY || row == 0 ? C_HOURS : C_MINUTES;
}

/* ======================================================================
 * the digits
 * ====================================================================*/

extern const uint8_t clock_fine_start[] asm("_binary_clock_fine_ttf_start");
extern const uint8_t clock_fine_end[] asm("_binary_clock_fine_ttf_end");
extern const uint8_t clock_medium_start[] asm("_binary_clock_medium_ttf_start");
extern const uint8_t clock_medium_end[] asm("_binary_clock_medium_ttf_end");
extern const uint8_t clock_bold_start[] asm("_binary_clock_bold_ttf_start");
extern const uint8_t clock_bold_end[] asm("_binary_clock_bold_ttf_end");

static sg_glyf_t s_font[UI_CLK_WEIGHTS];
static bool s_font_ok[UI_CLK_WEIGHTS];

/* an A8 image of a row */
typedef struct {
    lv_image_dsc_t dsc;
    uint8_t *a8;
    size_t cap;
    sg_clock_row_t row;
} img_t;

static void fonts_open(void)
{
    static bool done;
    if (done) return;
    done = true;
    const uint8_t *s[UI_CLK_WEIGHTS] = { clock_fine_start, clock_medium_start, clock_bold_start };
    const uint8_t *e[UI_CLK_WEIGHTS] = { clock_fine_end, clock_medium_end, clock_bold_end };
    for (int i = 0; i < UI_CLK_WEIGHTS; i++) {
        s_font_ok[i] = sg_glyf_open(&s_font[i], s[i], (size_t)(e[i] - s[i]));
        if (!s_font_ok[i]) ESP_LOGE(TAG, "clock font %d not readable", i);
    }
}

static bool img_room(img_t *m, size_t n)
{
    if (n <= m->cap) return true;
    uint8_t *a = heap_caps_aligned_alloc(128, n, MALLOC_CAP_SPIRAM);
    if (!a) return false;
    heap_caps_free(m->a8);
    m->a8 = a;
    m->cap = n;
    return true;
}

static void img_dsc(img_t *m, int w, int h)
{
    lv_image_cache_drop(&m->dsc);
    memset(&m->dsc, 0, sizeof(m->dsc));
    m->dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    m->dsc.header.cf = LV_COLOR_FORMAT_A8;
    m->dsc.header.w = (uint32_t)w;
    m->dsc.header.h = (uint32_t)h;
    m->dsc.header.stride = (uint32_t)w;
    m->dsc.data_size = (uint32_t)(w * h);
    m->dsc.data = m->a8;
}

/* value drawn at px into m */
static bool row_draw(img_t *m, int weight, int value, int px)
{
    sg_clock_row_t r;
    if (!s_font_ok[weight] || !sg_clock_measure(&s_font[weight], value, px, &r)) return false;
    size_t n = (size_t)r.w * r.h;
    float *work = heap_caps_malloc(n * sizeof(float), MALLOC_CAP_SPIRAM);
    if (!work || !img_room(m, n)) {
        heap_caps_free(work);
        return false;
    }
    memset(m->a8, 0, n);
    bool ok = sg_clock_draw(&s_font[weight], value, px, &r, m->a8, work);
    heap_caps_free(work);
    if (!ok) return false;
    m->row = r;
    img_dsc(m, r.w, r.h);
    return true;
}

/* what the rows show: the large ones with a half and a quarter, the small */
static struct {
    img_t big[2], half[2], quarter[2], small[2];
    bool ok, known;
    int hh, mm, weight;
    uint32_t us;                /* what the last drawing took */
} s_rows = { .hh = -1 };

typedef struct {
    bool known;
    int hh, mm;
    struct tm tm;
} now_t;

static now_t time_now(void)
{
    now_t n = { 0 };
    int64_t t = ui_now();
    n.known = t != 0;
    if (n.known) ui_time_local(t, &n.tm);
    sg_clock_values(n.known, n.tm.tm_hour, n.tm.tm_min, &n.hh, &n.mm);
    return n;
}

static bool mip(img_t *to, const img_t *from)
{
    int w = (from->dsc.header.w + 1) / 2, h = (from->dsc.header.h + 1) / 2;
    if (!img_room(to, (size_t)w * h)) return false;
    sg_a8_half(from->a8, (int)from->dsc.header.w, (int)from->dsc.header.h, to->a8);
    img_dsc(to, w, h);
    return true;
}

/* the rows as they are now; true: drawn again */
static bool rows_update(const now_t *n)
{
    int w = ui_standby_weight();
    if (s_rows.ok && s_rows.hh == n->hh && s_rows.mm == n->mm && s_rows.weight == w && s_rows.known == n->known)
        return false;
    fonts_open();
    int64_t t = esp_timer_get_time();
    s_rows.ok = false;
    bool ok = true;
    for (int i = 0; i < 2 && ok; i++) {
        int v = i ? n->mm : n->hh;
        ok = row_draw(&s_rows.big[i], w, v, SG_CLOCK_SIZE) && mip(&s_rows.half[i], &s_rows.big[i])
             && mip(&s_rows.quarter[i], &s_rows.half[i]) && row_draw(&s_rows.small[i], w, v, SG_CLOCK_SMALL);
    }
    s_rows.ok = ok;
    s_rows.hh = n->hh;
    s_rows.mm = n->mm;
    s_rows.weight = w;
    s_rows.known = n->known;
    s_rows.us = (uint32_t)(esp_timer_get_time() - t);
    if (ok) ESP_LOGD(TAG, "rows drawn in %lu us", (unsigned long)s_rows.us);
    else ESP_LOGE(TAG, "rows: not drawn");
    return true;
}

/* ======================================================================
 * a card of Settings > Lock: the two rows at 50 px
 * ====================================================================*/

#define MINI_PX     50
#define MINI_STEP   37          /* line height of the drawing's card */

static void mini_gone(lv_event_t *e)
{
    img_t *m = lv_event_get_user_data(e);
    for (int i = 0; i < 2; i++) {
        lv_image_cache_drop(&m[i].dsc);
        heap_caps_free(m[i].a8);
    }
    heap_caps_free(m);
}

lv_obj_t *ui_standby_mini(lv_obj_t *parent, ui_clk_weight_t w, ui_clk_colour_t c)
{
    fonts_open();
    now_t n = time_now();
    lv_obj_t *box = ui_box(parent);
    lv_obj_set_size(box, 100, 2 * MINI_STEP + 3);
    img_t *m = heap_caps_calloc(2, sizeof(img_t), MALLOC_CAP_SPIRAM);
    if (!m) return box;
    lv_obj_add_event_cb(box, mini_gone, LV_EVENT_DELETE, m);
    for (int i = 0; i < 2; i++) {
        if (!row_draw(&m[i], w, i ? n.mm : n.hh, MINI_PX)) continue;
        lv_obj_t *im = lv_image_create(box);
        lv_image_set_src(im, &m[i].dsc);
        lv_obj_set_style_image_recolor(im, lv_color_hex(n.known ? colour_of(c, i) : C_NO_TIME), 0);
        lv_obj_set_style_image_recolor_opa(im, LV_OPA_COVER, 0);
        float cx = m[i].row.ink_l + m[i].row.ink_w / 2;
        lv_obj_set_pos(im, (int)lroundf(50 - cx), i * MINI_STEP);
    }
    return box;
}

/* ======================================================================
 * the screen
 * ====================================================================*/

static struct {
    ui_sb_cfg_t cfg;
    lv_obj_t *root, *date, *row[2], *colon[2], *pill, *pill_ic, *pill_text;
    lv_obj_t *panel, *pad, *go_box, *go, *go_hit, *cover;
    int t0;
    float v;                    /* 0: the clock, 1: the PIN page */
    ui_go_face_t go_kind;
    int go_design;
    bool dark;
    bool remind;                /* Apps 19: an App has something to say */
    lv_timer_t *dark_t;
    /* the finger */
    bool pressed, moved, dragging_open, on_go;
    lv_point_t start;
    int64_t t_start;
    float v0;
    int32_t drag_y;
} s_sb;

/* the movement's pictures */
static struct {
    bool on;
    lv_draw_buf_t *date, *pill, *panel, *go, *go_ok;
    int date_x, date_y, pill_x, pill_y, panel_x, panel_y, go_x, go_y;
    uint8_t *scratch[2];        /* one per row: its blend is queued */
    size_t scratch_cap;
    uint8_t dot[SG_CLOCK_COLON_D * SG_CLOCK_COLON_D + 64];
    float to;                   /* the glide's end */
    uint32_t frames, scale_us;  /* for the log */
} s_mv;

static void layout(void);
static void glide_stop(void);
static void pad_build(void);

static void pin_wipe_pad(void)
{
    if (s_sb.pad) ui_pin_pad_clear(s_sb.pad);
}

/* ---- GO ---- */

static void go_paint(void)
{
    ui_go_face_t k = s_sb.cfg.deactivated ? UI_GO_FACE_MUTED : UI_GO_FACE_GO;
    if (s_sb.v >= 0.5f && s_sb.pad)
        k = ui_pin_pad_count(s_sb.pad) >= 4 ? UI_GO_FACE_OK : UI_GO_FACE_OK_LOW;
    int d = ui_go_design();
    if (s_sb.go && k == s_sb.go_kind && d == s_sb.go_design) return;
    if (s_sb.go) lv_obj_delete(s_sb.go);
    s_sb.go = ui_go_face(s_sb.go_box, (ui_go_design_t)d, k, GO_D);
    lv_obj_set_pos(s_sb.go, 44, 44);
    s_sb.go_kind = k;
    s_sb.go_design = d;
}

/* ---- the texts ---- */

static bool unread_shown(void)
{
    return !s_sb.cfg.deactivated && ui_standby_waiting() && s_sb.cfg.unread > 0;
}

static bool line_shown(bool known)
{
    return !known || s_sb.remind || unread_shown();
}

static void texts(const now_t *n)
{
    char t[96];
    if (n->known) {
        snprintf(t, sizeof(t), ui_lang() == UI_LANG_DE ? "%s, %d. %s" : "%s, %d %s", ui_weekday_long(n->tm.tm_wday),
                 n->tm.tm_mday, ui_month_long(n->tm.tm_mon));
    } else {
        snprintf(t, sizeof(t), "%s", ui_str(S_SB_NO_TIME));
    }
    if (strcmp(lv_label_get_text(s_sb.date), t) != 0) lv_label_set_text(s_sb.date, t);
    bool has = line_shown(n->known);
    lv_obj_set_hidden(s_sb.pill, !has);
    lv_obj_set_hidden(s_sb.pill_ic, !n->known || (s_sb.remind && !unread_shown()));   /* a bubble: messages */
    if (has) {
        size_t at = 0;
        if (s_sb.remind) at = (size_t)snprintf(t, sizeof(t), "%s%s", ui_str(S_SB_REMIND), n->known && unread_shown() ? ", " : "");
        if (!n->known && !at) snprintf(t, sizeof(t), "%s", ui_str(S_SB_COMES));
        else if (!n->known || !unread_shown()) t[at] = '\0';
        else if (s_sb.cfg.unread == 1) snprintf(t + at, sizeof(t) - at, "%s", ui_str(S_SB_NEW_1));
        else snprintf(t + at, sizeof(t) - at, ui_str(S_SB_NEW_N), (unsigned)s_sb.cfg.unread);
        if (strcmp(lv_label_get_text(s_sb.pill_text), t) != 0) lv_label_set_text(s_sb.pill_text, t);
    }
    s_sb.t0 = has ? SG_CLOCK_T0_LINE : SG_CLOCK_T0;
}

/* ---- at rest ---- */

/* where the rows stand at v (from the large rows), as objects */
static void place_rows(void)
{
    if (!s_rows.ok) return;
    sg_clock_place_t p;
    sg_clock_place(s_sb.v, s_sb.t0, &s_rows.big[0].row, &s_rows.big[1].row, &p);
    for (int i = 0; i < 2; i++) {
        const img_t *big = &s_rows.big[i], *m = s_sb.v >= 0.5f ? &s_rows.small[i] : big;
        int x = (int)lroundf(p.x[i]), y = (int)lroundf(p.y[i]);
        if (m != big) {
            /* the small image drawn at its own size: its ink's middle and
             * its baseline where the large one's are scaled to */
            float cx = p.x[i] + (big->row.ink_l + big->row.ink_w / 2) * p.scale;
            float base = p.y[i] + big->row.base * p.scale;
            x = (int)lroundf(cx - (m->row.ink_l + m->row.ink_w / 2));
            y = (int)lroundf(base - m->row.base);
        }
        /* set every time: a new minute is drawn into the same descriptor, and
         * the object takes its width from it only here */
        lv_image_set_src(s_sb.row[i], &m->dsc);
        lv_obj_set_pos(s_sb.row[i], x, y);
        lv_obj_invalidate(s_sb.row[i]);
    }
}

static void colours(bool known)
{
    for (int i = 0; i < 2; i++) {
        uint32_t c = known ? colour_of(ui_standby_colour(), i) : C_NO_TIME;
        lv_obj_set_style_image_recolor(s_sb.row[i], lv_color_hex(c), 0);
    }
}

/* everything at rest at s_sb.v (0 or 1) */
static void layout(void)
{
    if (!s_sb.root) return;
    now_t n = time_now();
    rows_update(&n);
    texts(&n);
    colours(n.known);
    bool pin_page = s_sb.v >= 0.5f;
    lv_obj_set_y(s_sb.date, sg_clock_date_y(s_sb.t0));
    lv_obj_set_y(s_sb.pill, sg_clock_line_y(s_sb.t0));
    lv_obj_set_hidden(s_sb.date, pin_page);
    if (pin_page) lv_obj_set_hidden(s_sb.pill, true);
    if (s_sb.panel) lv_obj_set_hidden(s_sb.panel, !pin_page);
    for (int i = 0; i < 2; i++) lv_obj_set_hidden(s_sb.colon[i], !pin_page);
    place_rows();
    go_paint();
}

/* ======================================================================
 * the movement
 * ====================================================================*/

static lv_draw_buf_t *snap_cf(lv_obj_t *o, int *x, int *y, lv_color_format_t cf)
{
    bool hidden = lv_obj_is_hidden(o);
    lv_obj_set_hidden(o, false);
    lv_obj_update_layout(o);
    lv_draw_buf_t *b = lv_snapshot_take(o, cf);
    lv_obj_set_hidden(o, hidden);
    if (!b) return NULL;
    lv_area_t a;
    lv_obj_get_coords(o, &a);
    int32_t ext = lv_obj_get_ext_draw_size(o);
    *x = a.x1 - ext;
    *y = a.y1 - ext;
    esp_cache_msync(b->data, b->data_size, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
    return b;
}

static lv_draw_buf_t *snap(lv_obj_t *o, int *x, int *y)
{
    return snap_cf(o, x, y, LV_COLOR_FORMAT_ARGB8888);
}

static void buf_free(lv_draw_buf_t **b)
{
    if (!*b) return;
    lv_draw_buf_destroy(*b);
    *b = NULL;
}

static void shots_free(void)
{
    buf_free(&s_mv.date);
    buf_free(&s_mv.pill);
    buf_free(&s_mv.panel);
    buf_free(&s_mv.go);
    buf_free(&s_mv.go_ok);
    for (int i = 0; i < 2; i++) {
        heap_caps_free(s_mv.scratch[i]);
        s_mv.scratch[i] = NULL;
    }
    s_mv.scratch_cap = 0;
}

/* one row at v: scaled from the nearest larger of its three images */
static void compose_row(int i, const sg_clock_place_t *p)
{
    const img_t *src = &s_rows.big[i];
    float f = p->scale;
    if (f <= 0.25f) src = &s_rows.quarter[i], f *= 4;
    else if (f <= 0.5f) src = &s_rows.half[i], f *= 2;
    float x = p->x[i], y = p->y[i];
    int ix = (int)floorf(x), iy = (int)floorf(y);
    float fx = x - ix, fy = y - iy;
    int dw = (int)ceilf(p->w[i] + fx) + 1, dh = (int)ceilf(p->h[i] + fy) + 1;
    int stride = (dw + 63) & ~63;
    size_t n = (size_t)stride * dh;
    if (n > s_mv.scratch_cap) return;
    int64_t t = esp_timer_get_time();
    sg_a8_scale(src->a8, (int)src->dsc.header.w, (int)src->dsc.header.h, s_mv.scratch[i], stride, dw, dh,
                (0.5f - fx) / f - 0.5f, (0.5f - fy) / f - 0.5f, 1.0f / f);
    s_mv.scale_us += (uint32_t)(esp_timer_get_time() - t);
    uint32_t c = s_rows.known ? colour_of(ui_standby_colour(), i) : C_NO_TIME;
    ui_nav_move_a8(s_mv.scratch[i], stride, dh, dw, dh, ix, iy, c, 255);
}

static void compose(void *ctx)
{
    (void)ctx;
    float v = s_sb.v;
    s_mv.frames++;
    sg_clock_place_t p;
    sg_clock_place(v, s_sb.t0, &s_rows.big[0].row, &s_rows.big[1].row, &p);
    /* the PIN entry is drawn with the ground in one pass, the ground around it */
    uint32_t po = (uint32_t)lroundf(p.panel_opa * 255);
    int top = UI_H, bottom = UI_H;
    if (s_mv.panel && po) {
        top = s_mv.panel_y + (int)lroundf(p.panel_dy);
        bottom = LV_MIN(UI_H, top + (int)s_mv.panel->header.h);
    }
    ui_nav_move_fill(0, 0, UI_W, LV_MIN(top, UI_H), C_GROUND);
    if (top < bottom) ui_nav_move_rows(s_mv.panel, top, po, C_GROUND);
    ui_nav_move_fill(0, bottom, UI_W, UI_H - bottom, C_GROUND);
    uint32_t head = (uint32_t)lroundf(p.head_opa * 255);
    if (s_mv.date && head) ui_nav_move_argb(s_mv.date, s_mv.date_x, s_mv.date_y, head);
    if (s_mv.pill && head) ui_nav_move_argb(s_mv.pill, s_mv.pill_x, s_mv.pill_y, head);
    compose_row(0, &p);
    compose_row(1, &p);
    uint32_t co = (uint32_t)lroundf(p.colon_opa * 255);
    if (co) {
        ui_nav_move_a8(s_mv.dot, SG_CLOCK_COLON_D, SG_CLOCK_COLON_D, SG_CLOCK_COLON_D, SG_CLOCK_COLON_D,
                       SG_CLOCK_COLON_X, SG_CLOCK_COLON_Y1, C_GOLD, co);
        ui_nav_move_a8(s_mv.dot, SG_CLOCK_COLON_D, SG_CLOCK_COLON_D, SG_CLOCK_COLON_D, SG_CLOCK_COLON_D,
                       SG_CLOCK_COLON_X, SG_CLOCK_COLON_Y2, C_GOLD, co);
    }
    lv_draw_buf_t *go = v > 0.5f ? s_mv.go_ok : s_mv.go;
    if (go) ui_nav_move_argb(go, s_mv.go_x, s_mv.go_y, 255);
}

static void dot_make(void)
{
    const int d = SG_CLOCK_COLON_D;
    for (int y = 0; y < d; y++) {
        for (int x = 0; x < d; x++) {
            float dx = x + 0.5f - d / 2.0f, dy = y + 0.5f - d / 2.0f;
            float c = d / 2.0f + 0.5f - sqrtf(dx * dx + dy * dy);
            s_mv.dot[y * d + x] = (uint8_t)(c >= 1 ? 255 : c <= 0 ? 0 : (int)(c * 255));
        }
    }
}

static void move_aborted(void *ctx)
{
    (void)ctx;
    s_mv.on = false;
    shots_free();
    glide_stop();
    if (s_sb.root) {
        s_sb.v = 0;
        lv_obj_set_style_opa(s_sb.root, LV_OPA_COVER, 0);
        pin_wipe_pad();
        layout();
    }
}

/* the pictures of the parts, then the frames are composed */
static bool move_begin(void)
{
    if (s_mv.on) return true;
    pad_build();
    if (!s_sb.root || !s_sb.panel || !s_rows.ok) return false;
    int64_t t = esp_timer_get_time();
    float v = s_sb.v;
    /* at rest as page 0 for the date, the line and GO; as page 1 for the pad */
    s_sb.v = 0;
    layout();
    s_mv.date = snap(s_sb.date, &s_mv.date_x, &s_mv.date_y);
    if (!lv_obj_is_hidden(s_sb.pill)) s_mv.pill = snap(s_sb.pill, &s_mv.pill_x, &s_mv.pill_y);
    s_mv.go = snap(s_sb.go_box, &s_mv.go_x, &s_mv.go_y);
    s_sb.v = 1;
    go_paint();
    s_mv.go_ok = snap(s_sb.go_box, &s_mv.go_x, &s_mv.go_y);
    /* opaque: its ground with it, so each frame draws it in one pass */
    lv_obj_set_style_bg_color(s_sb.panel, lv_color_hex(C_GROUND), 0);
    lv_obj_set_style_bg_opa(s_sb.panel, LV_OPA_COVER, 0);
    s_mv.panel = snap_cf(s_sb.panel, &s_mv.panel_x, &s_mv.panel_y, LV_COLOR_FORMAT_RGB888);
    lv_obj_set_style_bg_opa(s_sb.panel, LV_OPA_TRANSP, 0);
    s_sb.v = v;
    s_mv.scratch_cap = (size_t)448 * 272;
    for (int i = 0; i < 2; i++)
        s_mv.scratch[i] = heap_caps_aligned_alloc(128, s_mv.scratch_cap, MALLOC_CAP_SPIRAM);
    s_mv.frames = s_mv.scale_us = 0;
    dot_make();
    if (!s_mv.date || !s_mv.go || !s_mv.go_ok || !s_mv.panel || !s_mv.scratch[0] || !s_mv.scratch[1]
        || !ui_nav_move_start(compose, move_aborted, NULL)) {
        ESP_LOGW(TAG, "movement: no pictures, no motion");
        shots_free();
        layout();
        return false;
    }
    s_mv.on = true;
    lv_obj_set_style_opa(s_sb.root, LV_OPA_TRANSP, 0);
    ESP_LOGI(TAG, "movement: pictures in %lld us", (long long)(esp_timer_get_time() - t));
    return true;
}

static void move_set(float v)
{
    s_sb.v = v < 0 ? 0 : v > 1 ? 1 : v;
    if (s_mv.on) ui_nav_move_frame();
}

/* the screen at rest at 0 or 1 */
static void move_end(float to)
{
    if (s_mv.on) {
        ui_nav_move_stop();
        s_mv.on = false;
        if (s_mv.frames)
            ESP_LOGI(TAG, "movement: %lu frames, scaling %lu us per frame", (unsigned long)s_mv.frames,
                     (unsigned long)(s_mv.scale_us / s_mv.frames));
        shots_free();
        lv_obj_set_style_opa(s_sb.root, LV_OPA_COVER, 0);
    }
    s_sb.v = to;
    if (to < 0.5f) pin_wipe_pad();          /* back on the clock: the digits go */
    layout();
}

static void glide_exec(void *var, int32_t t)
{
    (void)var;
    move_set(t / 1000.0f);
}

static void glide_done(lv_anim_t *a)
{
    (void)a;
    move_end(s_mv.to);
}

static void glide_stop(void)
{
    lv_anim_delete(&s_sb, glide_exec);
}

/* ease-out cubic */
static int32_t glide_path(const lv_anim_t *a)
{
    float t = a->duration ? (float)a->act_time / a->duration : 1;
    if (t > 1) t = 1;
    float e = 1 - (1 - t) * (1 - t) * (1 - t);
    return a->start_value + (int32_t)lroundf((a->end_value - a->start_value) * e);
}

static void glide(float to, uint32_t ms)
{
    glide_stop();
    s_mv.to = to;
    /* already there (the finger took it all the way): nothing to glide */
    if (fabsf(to - s_sb.v) < 0.002f || !move_begin()) {
        move_end(to);
        return;
    }
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, &s_sb);
    lv_anim_set_exec_cb(&a, glide_exec);
    lv_anim_set_values(&a, (int32_t)lroundf(s_sb.v * 1000), (int32_t)lroundf(to * 1000));
    lv_anim_set_duration(&a, ui_ms(ms));
    lv_anim_set_path_cb(&a, glide_path);
    lv_anim_set_completed_cb(&a, glide_done);
    lv_anim_start(&a);
}

/* ======================================================================
 * the finger
 * ====================================================================*/

static void tapped(bool on_go)
{
    if (s_sb.cfg.pin) {
        if (s_sb.v < 0.5f) glide(1, GLIDE_IN_MS);
        else if (on_go) ui_pin_pad_ok(s_sb.pad);
        return;
    }
    if (s_sb.cfg.open) s_sb.cfg.open();
}

static void touch_event(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    lv_indev_t *indev = lv_indev_active();
    lv_point_t p = { 0 };
    if (indev) lv_indev_get_point(indev, &p);
    if (code == LV_EVENT_PRESSED) {
        s_sb.on_go = lv_event_get_current_target(e) == s_sb.go_hit;
        s_sb.pressed = true;
        s_sb.moved = s_sb.dragging_open = false;
        s_sb.start = p;
        s_sb.t_start = esp_timer_get_time();
        if (s_mv.on) glide_stop();
        s_sb.v0 = s_sb.v;
        return;
    }
    if (!s_sb.pressed) return;
    int32_t dy = s_sb.start.y - p.y;
    if (code == LV_EVENT_PRESSING) {
        if (!s_sb.moved && LV_ABS(dy) <= DRAG_SLOP) return;
        if (!s_sb.moved) {
            s_sb.moved = true;
            if (s_sb.cfg.pin) move_begin();
            else if (dy > 0 && s_sb.cfg.drag_begin) s_sb.dragging_open = s_sb.cfg.drag_begin();
        }
        if (s_mv.on || s_sb.dragging_open) ui_nav_move_follow(indev);
        if (s_sb.cfg.pin) {
            move_set(s_sb.v0 + (float)dy / PULL_PX);
        } else if (s_sb.dragging_open) {
            s_sb.drag_y = LV_MAX(0, dy);
            ui_nav_unlock_drag_set(s_sb.drag_y);
        }
        return;
    }
    if (code != LV_EVENT_RELEASED && code != LV_EVENT_PRESS_LOST) return;
    s_sb.pressed = false;
    ui_nav_move_follow(NULL);
    int64_t us = esp_timer_get_time() - s_sb.t_start;
    bool fast = dy > 0 && us > 0 && (float)dy * 1000 / us > 0.5f;       /* px per ms */
    if (!s_sb.moved) {
        if (code == LV_EVENT_RELEASED) {
            if (s_mv.on) glide(s_sb.v > 0.5f ? 1 : 0, GLIDE_OUT_MS);
            else tapped(s_sb.on_go);
        }
        return;
    }
    if (s_sb.cfg.pin) {
        bool in = s_sb.v > (s_sb.v0 > 0.5f ? 0.7f : 0.3f) || fast;
        if (code == LV_EVENT_PRESS_LOST) in = s_sb.v0 > 0.5f;
        glide(in ? 1 : 0, GLIDE_IN_MS);
    } else if (s_sb.dragging_open) {
        s_sb.dragging_open = false;
        bool open = code == LV_EVENT_RELEASED && (dy > OPEN_PX || fast);
        if (s_sb.cfg.drag_release) s_sb.cfg.drag_release(open);
    } else if (code == LV_EVENT_RELEASED && (dy > OPEN_PX || fast)) {
        /* Deactivated: the profile opens first; the slide comes with it */
        if (s_sb.cfg.open) s_sb.cfg.open();
    }
}

static void touch_on(lv_obj_t *o)
{
    lv_obj_set_clickable(o, true);
    lv_obj_add_event_cb(o, touch_event, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(o, touch_event, LV_EVENT_PRESSING, NULL);
    lv_obj_add_event_cb(o, touch_event, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(o, touch_event, LV_EVENT_PRESS_LOST, NULL);
}

/* the pad's way back */
static void pad_back(void *user)
{
    (void)user;
    pin_wipe_pad();
    glide(0, GLIDE_OUT_MS);
}

static void pad_changed(void *user)
{
    (void)user;
    if (!s_mv.on && s_sb.go) go_paint();
}

static void pad_ok(const char *pin, void *user)
{
    (void)user;
    if (s_sb.cfg.pin_ok) s_sb.cfg.pin_ok(pin, NULL);
}

/* ======================================================================
 * dark
 * ====================================================================*/

static void cover_gone(void *u)
{
    lv_obj_t *c = u;
    if (s_sb.cover == c) s_sb.cover = NULL;
    lv_obj_delete(c);
}

/* the touch that brings the light back does nothing else */
static void cover_event(lv_event_t *e)
{
    lv_obj_t *c = lv_event_get_current_target(e);
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_PRESSED && s_sb.dark) {
        s_sb.dark = false;
        p4_backlight_set(ui_brightness());
        ESP_LOGI(TAG, "dark: touched, the light is on");
    } else if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        lv_async_call(cover_gone, c);
    }
}

static void darken(void)
{
    if (!s_sb.root || s_sb.dark) return;
    s_sb.dark = true;
    if (!s_sb.cover) {
        s_sb.cover = ui_box(s_sb.root);
        lv_obj_set_size(s_sb.cover, UI_W, UI_H);
        lv_obj_set_clickable(s_sb.cover, true);
        lv_obj_add_event_cb(s_sb.cover, cover_event, LV_EVENT_PRESSED, NULL);
        lv_obj_add_event_cb(s_sb.cover, cover_event, LV_EVENT_RELEASED, NULL);
        lv_obj_add_event_cb(s_sb.cover, cover_event, LV_EVENT_PRESS_LOST, NULL);
    }
    p4_backlight_set(0);
    ESP_LOGI(TAG, "dark: the backlight off");
    /* the PIN page does not stay in the dark: the typed digits are wiped and
     * the next light shows the clock */
    if (s_sb.v >= 0.5f) {
        move_end(0);
        ESP_LOGI(TAG, "dark: the PIN page is closed, its digits wiped");
    }
}

static void dark_tick(lv_timer_t *t)
{
    (void)t;
    if (!s_sb.root || s_sb.dark || s_mv.on || s_sb.pressed) return;
    if (lv_display_get_inactive_time(NULL) >= UI_STANDBY_DARK_MS) darken();
}

/* ======================================================================
 * build and drop
 * ====================================================================*/

static void pad_build(void)
{
    if (!s_sb.panel || s_sb.pad) return;
    s_sb.pad = ui_pin_pad_lock(s_sb.panel, pad_ok, pad_back, pad_changed, NULL);
    ui_pin_pad_text(s_sb.pad, ui_str(S_PIN_ENTER), false);
}

static void pad_async(void *root)
{
    if (root == s_sb.root) pad_build();
}

static void root_gone(lv_event_t *e)
{
    (void)e;
    if (s_sb.dark_t) lv_timer_delete(s_sb.dark_t);
    memset(&s_sb, 0, sizeof(s_sb));
}

/* the speech bubble of the line below, 20 px */
static lv_obj_t *bubble(lv_obj_t *parent)
{
    static const lv_point_precise_t pt[] = { { 3, 4 }, { 17, 4 }, { 17, 14 }, { 8, 14 }, { 4, 17 }, { 4, 14 },
                                             { 3, 14 }, { 3, 4 } };
    lv_obj_t *l = lv_line_create(parent);
    lv_line_set_points(l, pt, sizeof(pt) / sizeof(pt[0]));
    lv_obj_set_size(l, 20, 20);
    lv_obj_set_style_line_width(l, 2, 0);
    lv_obj_set_style_line_rounded(l, true, 0);
    lv_obj_set_style_line_color(l, lv_color_hex(C_GOLD), 0);
    return l;
}

lv_obj_t *ui_standby_show(const ui_sb_cfg_t *cfg)
{
    ui_standby_drop();
    s_sb.cfg = *cfg;
    lv_obj_t *r = ui_box(lv_layer_top());
    s_sb.root = r;
    lv_obj_set_size(r, UI_W, UI_H);
    lv_obj_set_style_bg_color(r, lv_color_hex(C_GROUND), 0);
    lv_obj_set_style_bg_opa(r, LV_OPA_COVER, 0);
    lv_obj_add_event_cb(r, root_gone, LV_EVENT_DELETE, NULL);
    touch_on(r);

    s_sb.date = ui_label_center(r, &ui_font_gsf_500_24, C_PILL_TEXT, 32, UI_W, "");
    lv_obj_set_pos(s_sb.date, 0, 0);
    s_sb.pill = ui_box(r);
    lv_obj_set_size(s_sb.pill, LV_SIZE_CONTENT, 44);
    lv_obj_set_style_radius(s_sb.pill, 22, 0);
    lv_obj_set_style_bg_color(s_sb.pill, lv_color_hex(C_PILL), 0);
    lv_obj_set_style_bg_opa(s_sb.pill, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_hor(s_sb.pill, 20, 0);
    lv_obj_set_style_pad_column(s_sb.pill, 10, 0);
    lv_obj_set_flex_flow(s_sb.pill, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(s_sb.pill, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_align(s_sb.pill, LV_ALIGN_TOP_MID);
    s_sb.pill_ic = bubble(s_sb.pill);
    s_sb.pill_text = ui_label(s_sb.pill, &ui_font_gsf_500_18, C_PILL_TEXT, 24, "");

    for (int i = 0; i < 2; i++) {
        s_sb.row[i] = lv_image_create(r);
        lv_obj_set_style_image_recolor_opa(s_sb.row[i], LV_OPA_COVER, 0);
        lv_obj_set_clickable(s_sb.row[i], false);
    }
    for (int i = 0; i < 2; i++) {
        lv_obj_t *d = ui_box(r);
        lv_obj_set_size(d, SG_CLOCK_COLON_D, SG_CLOCK_COLON_D);
        lv_obj_set_pos(d, SG_CLOCK_COLON_X, i ? SG_CLOCK_COLON_Y2 : SG_CLOCK_COLON_Y1);
        lv_obj_set_style_radius(d, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(d, lv_color_hex(C_GOLD), 0);
        lv_obj_set_style_bg_opa(d, LV_OPA_COVER, 0);
        s_sb.colon[i] = d;
    }
    if (cfg->pin) {
        s_sb.panel = ui_box(r);
        lv_obj_set_size(s_sb.panel, UI_W, PANEL_H);
        lv_obj_set_pos(s_sb.panel, 0, PANEL_Y);
        lv_obj_set_hidden(s_sb.panel, true);
    }
    s_sb.go_box = ui_box(r);
    lv_obj_set_size(s_sb.go_box, GO_D + 88, GO_D + 88);
    lv_obj_set_pos(s_sb.go_box, GO_X - 44, GO_Y - 44);
    s_sb.go_hit = ui_box(r);
    lv_obj_set_size(s_sb.go_hit, GO_D, GO_D);
    lv_obj_set_pos(s_sb.go_hit, GO_X, GO_Y);
    lv_obj_set_ext_click_area(s_sb.go_hit, 10);
    touch_on(s_sb.go_hit);
    s_sb.v = 0;
    s_sb.go_design = -1;
    layout();
    s_sb.dark_t = lv_timer_create(dark_tick, 500, NULL);
    lv_display_trigger_activity(NULL);
    /* the pad only shows after a pull or a tap: built once the clock is on
     * the panel, so the lock's first picture does not wait for it */
    if (cfg->pin) lv_async_call(pad_async, r);
    return r;
}

void ui_standby_drop(void)
{
    if (s_mv.on) {
        glide_stop();
        ui_nav_move_stop();
        s_mv.on = false;
    }
    shots_free();
    glide_stop();
    bool dark = s_sb.dark;
    if (s_sb.root) lv_obj_delete(s_sb.root);
    if (dark) p4_backlight_set(ui_brightness());
}

lv_obj_t *ui_standby_obj(void)
{
    return s_sb.root;
}

lv_obj_t *ui_standby_pad(void)
{
    return s_sb.pad;
}

void ui_standby_unread(int n)
{
    if (!s_sb.root || n == s_sb.cfg.unread) return;
    s_sb.cfg.unread = n;
    if (!s_mv.on) layout();
}

void ui_standby_remind(bool on)
{
    if (!s_sb.root) return;
    bool was = s_sb.remind;
    s_sb.remind = on;
    if (on && s_sb.dark) {
        s_sb.dark = false;
        lv_obj_t *c = s_sb.cover;
        s_sb.cover = NULL;
        if (c) lv_obj_delete(c);
        p4_backlight_set(ui_brightness());
        ESP_LOGI(TAG, "dark: a reminder, the light is on");
    }
    if (on) lv_display_trigger_activity(NULL);      /* dark again after the usual time */
    if (was != on && !s_mv.on) layout();
}

void ui_standby_restored(void)
{
    if (s_sb.root) lv_obj_set_style_opa(s_sb.root, LV_OPA_COVER, 0);
}

bool ui_standby_page(bool pin_page)
{
    if (!s_sb.root || !s_sb.panel) return false;
    pad_build();
    glide_stop();
    move_end(pin_page ? 1 : 0);
    return true;
}

bool ui_standby_darken(void)
{
    darken();
    return s_sb.dark;
}

void ui_standby_state(char *out, size_t cap)
{
    if (!s_sb.root) {
        snprintf(out, cap, "standby: not shown");
        return;
    }
    snprintf(out, cap, "standby: %s%s%s%s, t0 %d, %02d:%02d %s, unread %d, rows %lu us", s_sb.v >= 0.5f ? "pin page" : "clock",
             s_sb.dark ? ", dark" : "", s_sb.cfg.deactivated ? ", deactivated" : "", s_sb.remind ? ", reminder" : "", s_sb.t0, s_rows.hh, s_rows.mm,
             s_rows.known ? "known" : "unknown", s_sb.cfg.unread, (unsigned long)s_rows.us);
}

/* ======================================================================
 * the minute
 * ====================================================================*/

static void minute_tick(lv_timer_t *t)
{
    (void)t;
    now_t n = time_now();
    bool drawn = rows_update(&n);
    if (drawn && s_sb.root && !s_mv.on) layout();
}

void ui_standby_init(void)
{
    static bool done;
    if (done) return;
    done = true;
    prefs_load();
    ui_go_design_load();
    fonts_open();
    now_t n = time_now();
    rows_update(&n);
    lv_timer_create(minute_tick, 1000, NULL);
}
