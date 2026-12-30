/**
 * SimpleGo - ui_pin_pad.c
 * The PIN entry (ui_pin_pad.h). Phone 40: a second look for the locked
 * device (ui_pin_pad_lock, the Standby screen's PIN page): the same pad,
 * the same buffer and wipe; larger keys, dots that grow, OK outside (GO).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_pin_pad.h"
#include "theme/ui_theme.h"
#include "ui_strings.h"
#include "ui_spring.h"
#include "sg_profile.h"

#include <string.h>
#include "sodium.h"

#define KEY         88
#define GAP_X       24
#define GAP_Y       14
#define PAD_W       (3 * KEY + 2 * GAP_X)
#define PAD_Y       (UI_H - 32 - (4 * KEY + 3 * GAP_Y))
#define DOT         14
#define DOTS_Y      (PAD_Y - 56)
#define TEXT_Y      (DOTS_Y - 42)

#define C_DIGIT     0x1C1C1F
#define C_DIGIT_P   0x313136
#define C_DEL_P     0x1C1C1F
#define C_DOT_OFF   0x3A3A40
#define C_WRONG     0xE8857B

/* the locked device's pad (page.html): keys 104 round, gaps 16 and 12; the
 * line at 10 and the dots at 58 below the pad's top, the keys at 106 */
#define L_KEY       104
#define L_GAP_X     16
#define L_GAP_Y     12
#define L_PAD_W     (3 * L_KEY + 2 * L_GAP_X)
#define L_TEXT_Y    10
#define L_DOTS_Y    58
#define L_KEYS_Y    106
#define L_DOT       18
#define L_DOT_EMPTY 8
#define L_DOT_GAP   12
#define C_L_KEY     0x211E16
#define C_L_KEY_P   0x4A3F1E
#define C_L_TEXT    0xF5E3AC
#define C_L_DOT     0x4A4535
#define C_L_GOLD    0xD4AF37
#define C_L_WRONG   0xF09A8E

enum { K_DEL = 10, K_OK = 11, K_BACK = 12 };

typedef struct {
    ui_pin_cb_t cb;
    void *user;
    char pin[SG_PIN_MAX + 1];
    int n;
    bool off;
    bool lock;                  /* the locked device's look */
    ui_pin_note_cb_t back, changed;
    lv_obj_t *text, *dots, *dot[SG_PIN_MAX], *ok, *keys;
} pad_t;

#define PADS_MAX 4
static lv_obj_t *s_pads[PADS_MAX];      /* newest last (tests) */
static int s_npads;

/* a locked pad's dot grows (or shrinks back) as its digit comes */
static void dot_size(void *var, int32_t v)
{
    lv_obj_set_size(var, v, v);
    lv_obj_center(var);
}

static void dot_show(lv_obj_t *d, bool on)
{
    lv_obj_t *in = lv_obj_get_child(d, 0);
    int to = on ? L_DOT : L_DOT_EMPTY;
    lv_obj_set_style_bg_color(in, UI_COL(on ? C_L_GOLD : C_L_DOT), 0);
    lv_anim_delete(in, dot_size);
    if (lv_obj_get_style_width(in, 0) == to) return;
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, in);
    lv_anim_set_exec_cb(&a, dot_size);
    lv_anim_set_values(&a, lv_obj_get_style_width(in, 0), to);
    lv_anim_set_duration(&a, ui_ms(220));
    lv_anim_set_path_cb(&a, on ? lv_anim_path_overshoot : lv_anim_path_ease_out);
    lv_anim_start(&a);
}

static void paint(pad_t *p)
{
    /* at least four, then one per digit */
    int shown = p->n > SG_PIN_MIN ? p->n : SG_PIN_MIN;
    for (int i = 0; i < SG_PIN_MAX; i++) {
        bool on = i < p->n;
        lv_obj_set_hidden(p->dot[i], i >= shown);
        if (p->lock) {
            dot_show(p->dot[i], on);
            continue;
        }
        lv_obj_set_style_bg_opa(p->dot[i], on ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_color(p->dot[i], UI_COL(on ? UI_C_ACC : C_DOT_OFF), 0);
    }
    if (p->ok) lv_obj_set_style_opa(p->ok, !p->off && p->n >= SG_PIN_MIN ? LV_OPA_COVER : LV_OPA_40, 0);
    if (p->changed) p->changed(p->user);
}

static void wipe(pad_t *p)
{
    sodium_memzero(p->pin, sizeof(p->pin));
    p->n = 0;
}

static void shake_cb(void *var, int32_t v)
{
    static const int8_t k[] = { 0, -10, 9, -6, 4, 0 };
    int i = v / 84, f = v % 84;
    lv_obj_set_style_translate_x(var, i >= 5 ? 0 : k[i] + (k[i + 1] - k[i]) * f / 84, 0);
}

static void shake_done(lv_anim_t *a)
{
    ui_pin_pad_clear(lv_obj_get_parent((lv_obj_t *)a->var));
}

static void key_do(lv_obj_t *pad, int k)
{
    pad_t *p = lv_obj_get_user_data(pad);
    /* the way back works while a wait or a check holds the keys */
    if (!p || (p->off && k != K_BACK)) return;
    /* a key ends the shake of a wrong entry: it starts the next one */
    if (lv_anim_get(p->dots, shake_cb)) {
        lv_anim_delete(p->dots, shake_cb);
        lv_obj_set_style_translate_x(p->dots, 0, 0);
        wipe(p);
    }
    if (k == K_OK) {
        if (p->n < SG_PIN_MIN || !p->cb) return;
        char t[SG_PIN_MAX + 1];
        memcpy(t, p->pin, sizeof(t));
        p->cb(t, p->user);              /* may delete the pad */
        sodium_memzero(t, sizeof(t));
        return;
    }
    if (k == K_BACK) {
        if (p->back) p->back(p->user);
        return;
    }
    if (k == K_DEL) {
        if (p->n > 0) p->pin[--p->n] = '\0';
    } else if (p->n < SG_PIN_MAX) {
        p->pin[p->n++] = (char)('0' + k);
        p->pin[p->n] = '\0';
    }
    paint(p);
}

static void key_cb(lv_event_t *e)
{
    lv_obj_t *b = lv_event_get_current_target(e);
    key_do(lv_obj_get_parent(lv_obj_get_parent(b)), (int)(intptr_t)lv_obj_get_user_data(b));
}

/* held: all digits go */
static void del_long(lv_event_t *e)
{
    lv_obj_t *b = lv_event_get_current_target(e);
    lv_obj_t *pad = lv_obj_get_parent(lv_obj_get_parent(b));
    pad_t *p = lv_obj_get_user_data(pad);
    if (p && !p->off) ui_pin_pad_clear(pad);
}

static void deleted(lv_event_t *e)
{
    lv_obj_t *pad = lv_event_get_current_target(e);
    pad_t *p = lv_obj_get_user_data(pad);
    for (int i = 0; i < s_npads; i++) {
        if (s_pads[i] != pad) continue;
        memmove(&s_pads[i], &s_pads[i + 1], sizeof(s_pads[0]) * (size_t)(s_npads - i - 1));
        s_npads--;
        break;
    }
    if (p) {
        lv_anim_delete(p->dots, shake_cb);
        sodium_memzero(p, sizeof(*p));
        lv_free(p);
    }
    lv_obj_set_user_data(pad, NULL);
}

static lv_style_t s_l_key, s_l_key_p;
static lv_style_transition_dsc_t s_l_tr, s_l_tr_p;

void ui_pin_pad_on_change(lv_obj_t *pad, ui_pin_note_cb_t changed)
{
    pad_t *p = lv_obj_get_user_data(pad);
    if (p) p->changed = changed;
}

/* round; under the finger squarer and lighter (60 ms in, 240 ms out) */
static void lock_styles(void)
{
    static bool made;
    if (made) return;
    made = true;
    static const lv_style_prop_t props[] = { LV_STYLE_RADIUS, LV_STYLE_BG_COLOR, 0 };
    lv_style_transition_dsc_init(&s_l_tr, props, lv_anim_path_overshoot, ui_ms(240), 0, NULL);
    lv_style_transition_dsc_init(&s_l_tr_p, props, lv_anim_path_ease_out, ui_ms(60), 0, NULL);
    lv_style_init(&s_l_key);
    lv_style_set_radius(&s_l_key, L_KEY / 2);
    lv_style_set_bg_opa(&s_l_key, LV_OPA_COVER);
    lv_style_set_bg_color(&s_l_key, UI_COL(C_L_KEY));
    lv_style_set_transition(&s_l_key, &s_l_tr);
    lv_style_init(&s_l_key_p);
    lv_style_set_radius(&s_l_key_p, 28);
    lv_style_set_bg_color(&s_l_key_p, UI_COL(C_L_KEY_P));
    lv_style_set_transition(&s_l_key_p, &s_l_tr_p);
}

/* a chevron down (30 px), the way back to the clock */
static void chevron(lv_obj_t *b)
{
    static const lv_point_precise_t pt[] = { { 6, 12 }, { 15, 21 }, { 24, 12 } };
    lv_obj_t *l = lv_line_create(b);
    lv_line_set_points(l, pt, 3);
    lv_obj_set_size(l, 30, 30);
    lv_obj_set_style_line_width(l, 3, 0);
    lv_obj_set_style_line_rounded(l, true, 0);
    lv_obj_set_style_line_color(l, UI_COL(C_L_GOLD), 0);
    lv_obj_center(l);
}

lv_obj_t *ui_pin_pad_lock(lv_obj_t *parent, ui_pin_cb_t cb, ui_pin_note_cb_t back, ui_pin_note_cb_t changed,
                          void *user)
{
    lock_styles();
    lv_obj_t *pad = ui_box(parent);
    lv_obj_set_size(pad, UI_W, L_KEYS_Y + 4 * L_KEY + 3 * L_GAP_Y);
    pad_t *p = lv_malloc_zeroed(sizeof(*p));
    if (!p) return pad;
    p->cb = cb;
    p->back = back;
    p->user = user;
    p->lock = true;
    lv_obj_set_user_data(pad, p);
    lv_obj_add_event_cb(pad, deleted, LV_EVENT_DELETE, NULL);
    p->text = ui_label_center(pad, &ui_font_gsf_500_24, C_L_TEXT, 32, UI_W, "");
    lv_obj_set_pos(p->text, 0, L_TEXT_Y);
    p->dots = ui_box(pad);
    lv_obj_set_size(p->dots, UI_W, L_DOT + 2);
    lv_obj_set_pos(p->dots, 0, L_DOTS_Y);
    lv_obj_set_flex_flow(p->dots, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(p->dots, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(p->dots, L_DOT_GAP, 0);
    for (int i = 0; i < SG_PIN_MAX; i++) {
        lv_obj_t *d = ui_box(p->dots);
        lv_obj_set_size(d, L_DOT, L_DOT);
        ui_overflow(d, 4);
        lv_obj_t *in = ui_box(d);
        lv_obj_set_size(in, L_DOT_EMPTY, L_DOT_EMPTY);
        lv_obj_set_style_radius(in, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_opa(in, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(in, UI_COL(C_L_DOT), 0);
        lv_obj_center(in);
        p->dot[i] = d;
    }
    p->keys = ui_box(pad);
    lv_obj_set_size(p->keys, L_PAD_W, 4 * L_KEY + 3 * L_GAP_Y);
    lv_obj_set_pos(p->keys, (UI_W - L_PAD_W) / 2, L_KEYS_Y);
    static const int8_t KEYS[12] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, K_BACK, 0, K_DEL };
    for (int i = 0; i < 12; i++) {
        int k = KEYS[i];
        lv_obj_t *b = ui_box(p->keys);
        lv_obj_set_size(b, L_KEY, L_KEY);
        lv_obj_set_pos(b, (i % 3) * (L_KEY + L_GAP_X), (i / 3) * (L_KEY + L_GAP_Y));
        if (k != K_BACK && k != K_DEL) {
            lv_obj_add_style(b, &s_l_key, 0);
            lv_obj_add_style(b, &s_l_key_p, LV_STATE_PRESSED);
        } else {
            lv_obj_set_style_radius(b, L_KEY / 2, 0);
            lv_obj_set_style_bg_color(b, UI_COL(C_L_KEY), LV_STATE_PRESSED);
            lv_obj_set_style_bg_opa(b, LV_OPA_COVER, LV_STATE_PRESSED);
        }
        lv_obj_set_user_data(b, (void *)(intptr_t)k);
        lv_obj_set_clickable(b, true);
        lv_obj_add_event_cb(b, key_cb, LV_EVENT_CLICKED, NULL);
        if (k == K_DEL) {
            lv_obj_add_event_cb(b, del_long, LV_EVENT_LONG_PRESSED, NULL);
            lv_obj_t *im = lv_image_create(b);
            lv_image_set_src(im, &ui_img_calc_del);
            lv_obj_set_style_image_recolor(im, UI_COL(C_L_GOLD), 0);
            lv_obj_set_style_image_recolor_opa(im, LV_OPA_COVER, 0);
            lv_obj_center(im);
        } else if (k == K_BACK) {
            chevron(b);
        } else {
            char t[2] = { (char)('0' + k), '\0' };
            lv_obj_center(ui_label(b, &ui_font_gsf_500_38, C_L_TEXT, 0, t));
        }
    }
    if (s_npads == PADS_MAX) {
        memmove(&s_pads[0], &s_pads[1], sizeof(s_pads[0]) * (PADS_MAX - 1));
        s_npads--;
    }
    s_pads[s_npads++] = pad;
    p->changed = changed;
    paint(p);
    return pad;
}

void ui_pin_pad_ok(lv_obj_t *pad)
{
    if (pad) key_do(pad, K_OK);
}

int ui_pin_pad_count(lv_obj_t *pad)
{
    pad_t *p = pad ? lv_obj_get_user_data(pad) : NULL;
    return p && !p->off ? p->n : 0;
}

lv_obj_t *ui_pin_pad(lv_obj_t *parent, bool head, ui_pin_cb_t cb, void *user)
{
    lv_obj_t *pad = ui_box(parent);
    lv_obj_set_size(pad, UI_W, UI_H);
    pad_t *p = lv_malloc_zeroed(sizeof(*p));
    if (!p) return pad;
    p->cb = cb;
    p->user = user;
    lv_obj_set_user_data(pad, p);
    lv_obj_add_event_cb(pad, deleted, LV_EVENT_DELETE, NULL);
    if (head) {
        lv_obj_t *ic = ui_icon(pad, &ui_img_lr_lock_84, 84);
        lv_obj_align(ic, LV_ALIGN_TOP_MID, 0, 48);
        lv_obj_t *t = ui_label_center(pad, UI_F_DISPLAY, UI_C_TEXT, 36, UI_W - 48, "SimpleGo");
        lv_obj_set_pos(t, 24, 156);
    }
    p->text = ui_label_center(pad, UI_F_BODY, UI_C_TEXT_SECONDARY, 23, UI_W - 48, "");
    lv_obj_set_pos(p->text, 24, TEXT_Y);
    p->dots = ui_box(pad);
    lv_obj_set_size(p->dots, UI_W, DOT);
    lv_obj_set_pos(p->dots, 0, DOTS_Y);
    lv_obj_set_flex_flow(p->dots, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(p->dots, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(p->dots, 14, 0);
    for (int i = 0; i < SG_PIN_MAX; i++) {
        lv_obj_t *d = ui_box(p->dots);
        lv_obj_set_size(d, DOT, DOT);
        lv_obj_set_style_radius(d, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(d, UI_COL(UI_C_ACC), 0);
        lv_obj_set_style_border_width(d, 2, 0);
        p->dot[i] = d;
    }
    p->keys = ui_box(pad);
    lv_obj_set_size(p->keys, PAD_W, 4 * KEY + 3 * GAP_Y);
    lv_obj_set_pos(p->keys, (UI_W - PAD_W) / 2, PAD_Y);
    ui_overflow(p->keys, 20);
    static const int8_t KEYS[12] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, K_DEL, 0, K_OK };
    for (int i = 0; i < 12; i++) {
        int k = KEYS[i];
        lv_obj_t *b = ui_box(p->keys);
        lv_obj_set_size(b, KEY, KEY);
        lv_obj_set_pos(b, (i % 3) * (KEY + GAP_X), (i / 3) * (KEY + GAP_Y));
        lv_obj_set_style_radius(b, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(b, UI_COL(k == K_OK ? UI_C_ACC_TOP : k == K_DEL ? UI_C_BACKGROUND : C_DIGIT), 0);
        if (k == K_OK) {
            /* the gold plate: top, 55 % accent, bottom */
            lv_obj_set_style_bg_grad_color(b, UI_COL(UI_C_ACC), 0);
            lv_obj_set_style_bg_grad_dir(b, LV_GRAD_DIR_VER, 0);
        }
        ui_style_pressable(b, k == K_OK ? UI_C_ACC_TOP : k == K_DEL ? C_DEL_P : C_DIGIT_P);
        lv_obj_set_user_data(b, (void *)(intptr_t)k);
        lv_obj_set_clickable(b, true);
        lv_obj_add_event_cb(b, key_cb, LV_EVENT_CLICKED, NULL);
        if (k == K_DEL) {
            lv_obj_add_event_cb(b, del_long, LV_EVENT_LONG_PRESSED, NULL);
            lv_obj_t *im = lv_image_create(b);
            lv_image_set_src(im, &ui_img_calc_del);
            lv_obj_center(im);
        } else if (k == K_OK) {
            p->ok = b;
            lv_obj_center(ui_label(b, UI_F_TITLE, UI_C_ON_GOLD, 0, "OK"));
        } else {
            char t[2] = { (char)('0' + k), '\0' };
            lv_obj_center(ui_label(b, &ui_font_inter_500_28, UI_C_TEXT, 0, t));
        }
    }
    if (s_npads == PADS_MAX) {
        memmove(&s_pads[0], &s_pads[1], sizeof(s_pads[0]) * (PADS_MAX - 1));
        s_npads--;
    }
    s_pads[s_npads++] = pad;
    paint(p);
    return pad;
}

void ui_pin_pad_text(lv_obj_t *pad, const char *text, bool warn)
{
    pad_t *p = pad ? lv_obj_get_user_data(pad) : NULL;
    if (!p) return;
    if (strcmp(lv_label_get_text(p->text), text) != 0) lv_label_set_text(p->text, text);
    uint32_t plain = p->lock ? C_L_TEXT : UI_C_TEXT_SECONDARY;
    lv_obj_set_style_text_color(p->text, UI_COL(warn ? (p->lock ? C_L_WRONG : C_WRONG) : plain), 0);
}

void ui_pin_pad_clear(lv_obj_t *pad)
{
    pad_t *p = pad ? lv_obj_get_user_data(pad) : NULL;
    if (!p) return;
    wipe(p);
    paint(p);
}

void ui_pin_pad_wrong(lv_obj_t *pad)
{
    pad_t *p = pad ? lv_obj_get_user_data(pad) : NULL;
    if (!p) return;
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, p->dots);
    lv_anim_set_exec_cb(&a, shake_cb);
    lv_anim_set_values(&a, 0, 420);
    lv_anim_set_duration(&a, ui_ms(420));
    lv_anim_set_completed_cb(&a, shake_done);
    lv_anim_start(&a);
}

void ui_pin_pad_enable(lv_obj_t *pad, bool on)
{
    pad_t *p = pad ? lv_obj_get_user_data(pad) : NULL;
    if (!p || p->off == !on) return;
    p->off = !on;
    if (p->lock) {
        /* the digits wait, the way back stays */
        for (uint32_t i = 0; i < lv_obj_get_child_count(p->keys); i++) {
            lv_obj_t *b = lv_obj_get_child(p->keys, (int32_t)i);
            if ((int)(intptr_t)lv_obj_get_user_data(b) != K_BACK)
                lv_obj_set_style_opa(b, on ? LV_OPA_COVER : 82, 0);
        }
    } else {
        lv_obj_set_style_opa(p->keys, on ? LV_OPA_COVER : LV_OPA_60, 0);
    }
    paint(p);
}

bool ui_pin_pad_test(const char *keys)
{
    lv_obj_t *pad = NULL;
    for (int i = s_npads - 1; i >= 0 && !pad; i--) {
        if (lv_obj_is_visible(s_pads[i])) pad = s_pads[i];
    }
    if (!pad) return false;
    for (; *keys; keys++) {
        if (*keys >= '0' && *keys <= '9') key_do(pad, *keys - '0');
        else if (*keys == 'D') key_do(pad, K_DEL);
        else if (*keys == 'C') ui_pin_pad_clear(pad);
        else if (*keys == '=') {
            key_do(pad, K_OK);
            return true;                /* the pad may be gone */
        } else return false;
    }
    return true;
}
