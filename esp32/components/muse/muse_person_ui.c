/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include "sdkconfig.h"
#include "muse_person_ui.h"

#if CONFIG_MUSE_PERSON_PICKER

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "muse_passcode_ui.h"
#include "muse_person.h"
#include "muse_state.h"

static const char *TAG = "muse_person_ui";

#define COLOR_BG 0x101B1B
#define COLOR_CARD 0x1E2D2A
#define COLOR_TEXT 0xF3F7F5
#define COLOR_DIM 0x93A89F
#define COLOR_BAD 0xF87171

typedef enum {
    UI_HOME,
    UI_PICKER,
    UI_PIN, /* entering a PIN to select */
    UI_SETPIN, /* Settings flow: current (change/off), new, confirm */
} ui_state_t;

typedef enum {
    FLOW_NONE,
    FLOW_SET, /* new, confirm */
    FLOW_CHANGE, /* current, new, confirm */
    FLOW_OFF, /* current, then off */
} flow_t;

static int s_w, s_h;
static bool s_round;
static const lv_font_t *s_cjk;
static ui_state_t s_state = UI_HOME;
static flow_t s_flow = FLOW_NONE;
static int s_flow_stage; /* 0 current, 1 new, 2 confirm */
static void (*s_flow_done)(bool changed);
static uint16_t s_pin_id;
static char s_pin_buf[MUSE_PERSON_PIN_DIGITS + 1];
static char s_pin_first[MUSE_PERSON_PIN_DIGITS + 1];
static uint32_t s_shown_epoch;
static uint32_t s_shown_rev;
static int s_chip_secs = -1;
static uint32_t s_ring_color;
static int s_ring_pulse = -1;

static lv_obj_t *s_parent; /* the face tile the screens live on */
static lv_obj_t *s_root; /* picker */
static lv_obj_t *s_hint;
static lv_obj_t *s_grid;
static lv_obj_t *s_pin_root;
static lv_obj_t *s_pin_title;
static lv_obj_t *s_pin_msg;
static lv_obj_t *s_dots[MUSE_PERSON_PIN_DIGITS];
static lv_obj_t *s_chip;
static int s_chip_y = 24;
static lv_obj_t *s_chip_label;
static lv_obj_t *s_chip_arc;
static lv_obj_t *s_ring; /* the identity ring on the screen's edge */
static lv_obj_t *s_pad;
static lv_obj_t *s_pin_back;
static lv_obj_t *s_dots_box;
static lv_obj_t *s_stars[10];

/* The person's symbol as a drawn shape (the CJK font has no geometric
 * glyphs): circle, triangle, square, star. */
static lv_obj_t *symbol_shape(lv_obj_t *parent, uint8_t symbol, uint32_t color, int size)
{
    lv_obj_t *s;
    switch (symbol & 3) {
    case MUSE_PERSON_SYM_TRIANGLE: {
        static const lv_point_precise_t tri[] = {{6, 1}, {11, 11}, {1, 11}, {6, 1}};
        s = lv_line_create(parent);
        lv_line_set_points(s, tri, 4);
        lv_obj_set_style_line_width(s, 2, 0);
        lv_obj_set_style_line_color(s, lv_color_hex(color), 0);
        lv_obj_set_style_line_rounded(s, true, 0);
        lv_obj_set_size(s, 12, 12);
        break;
    }
    case MUSE_PERSON_SYM_STAR: {
        static const lv_point_precise_t star[] = {{6, 0}, {7, 4}, {12, 4}, {8, 7}, {10, 12},
                                                  {6, 9}, {2, 12}, {4, 7}, {0, 4}, {5, 4}, {6, 0}};
        s = lv_line_create(parent);
        lv_line_set_points(s, star, 11);
        lv_obj_set_style_line_width(s, 2, 0);
        lv_obj_set_style_line_color(s, lv_color_hex(color), 0);
        lv_obj_set_style_line_rounded(s, true, 0);
        lv_obj_set_size(s, 12, 12);
        break;
    }
    default:
        s = lv_obj_create(parent);
        lv_obj_remove_style_all(s);
        lv_obj_set_size(s, size, size);
        lv_obj_set_style_radius(s, symbol == MUSE_PERSON_SYM_CIRCLE ? LV_RADIUS_CIRCLE : 2, 0);
        lv_obj_set_style_bg_color(s, lv_color_hex(color), 0);
        lv_obj_set_style_bg_opa(s, LV_OPA_COVER, 0);
        break;
    }
    lv_obj_remove_flag(s, LV_OBJ_FLAG_CLICKABLE);
    return s;
}

static lv_obj_t *make_label(lv_obj_t *parent, const lv_font_t *font, uint32_t color,
                            const char *text)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_label_set_text(l, text);
    lv_obj_remove_flag(l, LV_OBJ_FLAG_CLICKABLE);
    return l;
}

/* The caption font's CJK is 16 px; tiles scale it up (pixel font: the
 * scale stays crisp). */
static void scale_label(lv_obj_t *l, int pct)
{
    lv_obj_set_style_transform_scale_x(l, pct * 256 / 100, 0);
    lv_obj_set_style_transform_scale_y(l, pct * 256 / 100, 0);
}

static void show_home(void);
static void show_picker(void);
static void show_pin(uint16_t id, const char *title);
static void flow_finish(bool changed);

/* ---- small delights: a tile bounce, a wrong-PIN shake, success stars.
 * All bounded: stars are capped and deleted when their animation ends,
 * and nothing allocates per frame. ---- */

static void anim_scale(void *obj, int32_t v)
{
    lv_obj_set_style_transform_scale_x(obj, v, 0);
    lv_obj_set_style_transform_scale_y(obj, v, 0);
}

static void bounce(lv_obj_t *obj)
{
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, obj);
    lv_anim_set_exec_cb(&a, anim_scale);
    lv_anim_set_values(&a, 256, 300);
    lv_anim_set_duration(&a, 90);
    lv_anim_set_reverse_duration(&a, 110);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_start(&a);
}

static void anim_translate_x(void *obj, int32_t v)
{
    lv_obj_set_style_translate_x(obj, v, 0);
}

static void shake_done(lv_anim_t *a)
{
    lv_obj_set_style_translate_x(a->var, 0, 0);
}

static void shake(lv_obj_t *obj)
{
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, obj);
    lv_anim_set_exec_cb(&a, anim_translate_x);
    lv_anim_set_values(&a, -8, 8);
    lv_anim_set_duration(&a, 55);
    lv_anim_set_reverse_duration(&a, 55);
    lv_anim_set_repeat_count(&a, 3);
    lv_anim_set_completed_cb(&a, shake_done);
    lv_anim_start(&a);
}

static void anim_border_opa(void *obj, int32_t v)
{
    lv_obj_set_style_border_opa(obj, (lv_opa_t)v, 0);
}

static void breathe(lv_obj_t *avatar)
{
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, avatar);
    lv_anim_set_exec_cb(&a, anim_border_opa);
    lv_anim_set_values(&a, 165, 255);
    lv_anim_set_duration(&a, 1600);
    lv_anim_set_reverse_duration(&a, 1600);
    lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_in_out);
    lv_anim_start(&a);
}

static void anim_x(void *obj, int32_t v)
{
    lv_obj_set_x(obj, v);
}

static void anim_y(void *obj, int32_t v)
{
    lv_obj_set_y(obj, v);
}

static void anim_opa(void *obj, int32_t v)
{
    lv_obj_set_style_opa(obj, (lv_opa_t)v, 0);
}

static void star_done(lv_anim_t *a)
{
    lv_obj_t *obj = a->var;
    for (size_t i = 0; i < sizeof(s_stars) / sizeof(s_stars[0]); i++) {
        if (s_stars[i] == obj) {
            s_stars[i] = NULL;
        }
    }
    lv_obj_delete(obj);
}

static void clear_stars(void)
{
    for (size_t i = 0; i < sizeof(s_stars) / sizeof(s_stars[0]); i++) {
        if (s_stars[i]) {
            lv_anim_delete(s_stars[i], NULL);
            lv_obj_delete(s_stars[i]);
            s_stars[i] = NULL;
        }
    }
}

/* 8 stars/dots burst upward from `from`'s centre in the person's colour. */
static void spawn_stars(lv_obj_t *from, uint32_t color)
{
    if (!from) {
        return;
    }
    clear_stars();
    lv_area_t area;
    lv_obj_get_coords(from, &area);
    int cx = (area.x1 + area.x2) / 2;
    int cy = (area.y1 + area.y2) / 2;
    static const int dx[8] = {-64, -38, -14, 10, 34, 58, -24, 24};
    static const int dy[8] = {-70, -96, -84, -104, -88, -66, -48, -52};
    for (int i = 0; i < 8; i++) {
        lv_obj_t *s;
        if (i % 2 == 0) {
            /* A sparkle diamond (the CJK font has no star glyph). */
            s = lv_obj_create(s_parent);
            lv_obj_remove_style_all(s);
            lv_obj_set_size(s, 12, 12);
            lv_obj_set_style_radius(s, 2, 0);
            lv_obj_set_style_bg_color(s, lv_color_hex(i % 4 == 0 ? COLOR_TEXT : color), 0);
            lv_obj_set_style_bg_opa(s, LV_OPA_COVER, 0);
            lv_obj_set_style_transform_rotation(s, 450, 0);
        } else {
            s = lv_obj_create(s_parent);
            lv_obj_remove_style_all(s);
            lv_obj_set_size(s, 10, 10);
            lv_obj_set_style_radius(s, LV_RADIUS_CIRCLE, 0);
            lv_obj_set_style_bg_color(s, lv_color_hex(color), 0);
            lv_obj_set_style_bg_opa(s, LV_OPA_COVER, 0);
        }
        lv_obj_remove_flag(s, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_pos(s, cx - 8, cy - 8);
        s_stars[i] = s;
        uint32_t dur = 520 + (uint32_t)(i % 3) * 70;
        lv_anim_t a;
        lv_anim_init(&a);
        lv_anim_set_var(&a, s);
        lv_anim_set_exec_cb(&a, anim_x);
        lv_anim_set_values(&a, cx - 8, cx - 8 + dx[i]);
        lv_anim_set_duration(&a, dur);
        lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
        lv_anim_start(&a);
        lv_anim_set_exec_cb(&a, anim_y);
        lv_anim_set_values(&a, cy - 8, cy - 8 + dy[i]);
        lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
        lv_anim_start(&a);
        lv_anim_set_exec_cb(&a, anim_opa);
        lv_anim_set_values(&a, 255, 0);
        lv_anim_set_completed_cb(&a, star_done);
        lv_anim_start(&a);
    }
}

static void greet(const char *name)
{
    muse_state_set_caption("%s，我在聽喔", name);
}

static uint32_t person_color(uint16_t id)
{
    for (int i = 0; i < muse_person_count(); i++) {
        const muse_person_rec_t *r = muse_person_at(i);
        if (r && r->id == id) {
            return r->color;
        }
    }
    return 0x9CA3AF;
}

static void on_tile(lv_event_t *e)
{
    uint16_t id = (uint16_t)(uintptr_t)lv_event_get_user_data(e);
    lv_obj_t *tile = lv_event_get_target(e);
    bounce(tile);
    muse_person_result_t r = muse_person_pick(id);
    if (r == MUSE_PERSON_OK) {
        muse_person_snapshot_t s;
        muse_person_current(&s);
        spawn_stars(tile, person_color(id));
        greet(s.name);
        show_home();
    } else if (r == MUSE_PERSON_NEED_PIN) {
        const muse_person_rec_t *rec = NULL;
        for (int i = 0; i < muse_person_count(); i++) {
            const muse_person_rec_t *c = muse_person_at(i);
            if (c && c->id == id) {
                rec = c;
            }
        }
        show_pin(id, rec ? rec->name : "");
    } else if (r == MUSE_PERSON_LOCKED) {
        shake(tile);
        lv_label_set_text_fmt(s_hint, "先等 %d 秒喔",
                              (int)((muse_person_pin_lock_ms(id) + 999) / 1000));
    }
}

static lv_obj_t *make_tile(lv_obj_t *parent, uint16_t id, const char *name, uint32_t color,
                           uint8_t symbol, bool pin_on)
{
    lv_obj_t *tile = lv_button_create(parent);
    lv_obj_remove_style_all(tile);
    lv_obj_set_size(tile, 150, 156); /* two rows fit a round panel whole */
    lv_obj_set_style_bg_opa(tile, LV_OPA_TRANSP, 0);
    lv_obj_set_style_bg_color(tile, lv_color_hex(COLOR_CARD), LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(tile, LV_OPA_COVER, LV_STATE_PRESSED);
    lv_obj_set_style_radius(tile, 24, 0);
    lv_obj_set_flex_flow(tile, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(tile, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(tile, 6, 0);

    lv_obj_t *avatar = lv_obj_create(tile);
    lv_obj_remove_style_all(avatar);
    lv_obj_set_size(avatar, 92, 92);
    lv_obj_set_style_radius(avatar, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(avatar, lv_color_hex(COLOR_CARD), 0);
    lv_obj_set_style_bg_opa(avatar, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(avatar, lv_color_hex(color), 0);
    lv_obj_set_style_border_width(avatar, 5, 0);
    lv_obj_remove_flag(avatar, LV_OBJ_FLAG_CLICKABLE);

    /* The name's first UTF-8 character, large. */
    char initial[8] = {0};
    size_t n = 0;
    if (name[0]) {
        uint8_t c = (uint8_t)name[0];
        n = c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
        if (n > strlen(name)) {
            n = strlen(name);
        }
        memcpy(initial, name, n);
    }
    lv_obj_t *init = make_label(avatar, s_cjk, color, initial);
    scale_label(init, 220);
    lv_obj_center(init);

    lv_obj_t *badge = lv_obj_create(avatar);
    lv_obj_remove_style_all(badge);
    lv_obj_set_size(badge, 20, 20);
    lv_obj_set_style_radius(badge, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(badge, lv_color_hex(COLOR_CARD), 0);
    lv_obj_set_style_bg_opa(badge, LV_OPA_COVER, 0);
    lv_obj_remove_flag(badge, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *sym = symbol_shape(badge, symbol, color, 11);
    lv_obj_center(sym);
    lv_obj_align(badge, LV_ALIGN_BOTTOM_RIGHT, -4, -4);
    breathe(avatar); /* the colour ring slowly pulses while the picker waits */

    lv_obj_t *nm = make_label(tile, s_cjk, COLOR_TEXT, name);
    scale_label(nm, 150);
    if (pin_on) {
        make_label(tile, &lv_font_montserrat_14, COLOR_DIM, "PIN");
    }
    lv_obj_add_flag(tile, LV_OBJ_FLAG_GESTURE_BUBBLE); /* a swipe pages; a tap still picks */
    lv_obj_set_user_data(tile, (void *)(uintptr_t)id); /* the bench finds tiles by it */
    lv_obj_add_event_cb(tile, on_tile, LV_EVENT_CLICKED, (void *)(uintptr_t)id);
    return tile;
}

static void clear_anims(lv_obj_t *obj)
{
    lv_anim_delete(obj, NULL);
    uint32_t n = lv_obj_get_child_count(obj);
    for (uint32_t i = 0; i < n; i++) {
        clear_anims(lv_obj_get_child(obj, i));
    }
}

static void rebuild_tiles(void)
{
    clear_anims(s_grid);
    lv_obj_clean(s_grid);
    s_shown_rev = muse_person_roster_rev();
    int n = muse_person_count();
    for (int i = 0; i < n; i++) {
        const muse_person_rec_t *r = muse_person_at(i);
        if (r && (r->flags & MUSE_PERSON_FLAG_ENABLED)) {
            make_tile(s_grid, r->id, r->name, r->color, r->symbol, r->pin_on != 0);
        }
    }
    if (muse_person_guest_on()) {
        make_tile(s_grid, MUSE_PERSON_GUEST_ID, "訪客", 0x9CA3AF, MUSE_PERSON_SYM_STAR, false);
    }
}

static void show_picker(void)
{
    s_state = UI_PICKER;
    s_flow = FLOW_NONE;
    lv_label_set_text(s_hint, "點你的頭像");
    rebuild_tiles();
    lv_obj_remove_flag(s_root, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_pin_root, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_chip, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_ring, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_root);
    muse_person_picker_shown();
}

static void show_home(void)
{
    s_state = UI_HOME;
    lv_obj_add_flag(s_root, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_pin_root, LV_OBJ_FLAG_HIDDEN);
    s_chip_secs = -1; /* the tick redraws the chip */
}

/* ---- PIN pad ---- */

static void dots_update(void)
{
    size_t len = strlen(s_pin_buf);
    for (int i = 0; i < MUSE_PERSON_PIN_DIGITS; i++) {
        lv_obj_set_style_bg_color(s_dots[i],
                                  lv_color_hex((size_t)i < len ? COLOR_TEXT : COLOR_CARD), 0);
    }
}

static void pin_msg(const char *text, bool bad)
{
    lv_label_set_text(s_pin_msg, text);
    lv_obj_set_style_text_color(s_pin_msg, lv_color_hex(bad ? COLOR_BAD : COLOR_DIM), 0);
}

static void pin_reset(const char *msg)
{
    s_pin_buf[0] = '\0';
    dots_update();
    pin_msg(msg, false);
}

/* The PIN pad lives on the face tile (swipes page away from it), but
 * Settings' PIN flows run over Settings: borrow it onto the top layer
 * for those, and put it back after. */
static void pin_parent(bool over_settings)
{
    lv_obj_t *want = over_settings ? lv_layer_top() : s_parent;
    if (lv_obj_get_parent(s_pin_root) != want) {
        lv_obj_set_parent(s_pin_root, want);
        lv_obj_set_pos(s_pin_root, 0, 0);
    }
    lv_obj_move_foreground(s_pin_root);
}

static void flow_finish(bool changed)
{
    void (*done)(bool) = s_flow_done;
    s_flow = FLOW_NONE;
    s_flow_done = NULL;
    pin_parent(false);
    show_home();
    if (done) {
        done(changed);
    }
}

static void pin_submit(void)
{
    if (s_state == UI_PIN) {
        muse_person_result_t r = muse_person_enter_pin(s_pin_id, s_pin_buf);
        if (r == MUSE_PERSON_OK) {
            muse_person_snapshot_t s;
            muse_person_current(&s);
            spawn_stars(s_pin_title, person_color(s_pin_id));
            greet(s.name);
            show_home();
        } else if (r == MUSE_PERSON_LOCKED_NOW || r == MUSE_PERSON_LOCKED) {
            shake(s_dots_box);
            pin_reset("");
            pin_msg("試太多次囉，請找爸爸媽媽幫忙", true);
        } else {
            shake(s_dots_box);
            pin_reset("");
            pin_msg("PIN 不對，再試一次", true);
        }
        return;
    }
    /* Settings flows. */
    if (s_flow_stage == 0) { /* current PIN first (change/off) */
        muse_person_result_t r = muse_person_verify_pin(s_pin_id, s_pin_buf);
        if (r != MUSE_PERSON_OK) {
            shake(s_dots_box);
            pin_reset("");
            pin_msg(r == MUSE_PERSON_LOCKED || r == MUSE_PERSON_LOCKED_NOW
                        ? "試太多次囉，先等一下"
                        : "PIN 不對，再試一次",
                    true);
            return;
        }
        if (s_flow == FLOW_OFF) {
            muse_person_turn_pin_off(s_pin_id);
            flow_finish(true);
            return;
        }
        s_flow_stage = 1;
        pin_reset("輸入新的 PIN");
        return;
    }
    if (s_flow_stage == 1) {
        memcpy(s_pin_first, s_pin_buf, sizeof(s_pin_first));
        s_flow_stage = 2;
        pin_reset("再輸入一次新的 PIN");
        return;
    }
    if (strcmp(s_pin_first, s_pin_buf) != 0) {
        s_flow_stage = 1;
        shake(s_dots_box);
        pin_reset("");
        pin_msg("兩次不一樣，重新輸入", true);
        return;
    }
    bool ok = muse_person_set_pin_now(s_pin_id, s_pin_buf);
    flow_finish(ok);
}

static void on_key(lv_event_t *e)
{
    const char *k = lv_event_get_user_data(e);
    size_t len = strlen(s_pin_buf);
    if (strcmp(k, "clr") == 0) {
        s_pin_buf[0] = '\0';
    } else if (strcmp(k, "del") == 0) {
        if (len) {
            s_pin_buf[len - 1] = '\0';
        }
    } else if (len < MUSE_PERSON_PIN_DIGITS) {
        s_pin_buf[len] = k[0];
        s_pin_buf[len + 1] = '\0';
    }
    dots_update();
    if (strlen(s_pin_buf) == MUSE_PERSON_PIN_DIGITS) {
        pin_submit();
    }
}

static void on_pin_back(lv_event_t *e)
{
    (void)e;
    if (s_state == UI_SETPIN) {
        flow_finish(false);
    } else {
        show_picker();
    }
}

static void show_pin(uint16_t id, const char *title)
{
    s_pin_id = id;
    s_state = UI_PIN;
    pin_parent(false);
    lv_label_set_text(s_pin_title, title);
    pin_reset("輸入你的 PIN");
    lv_obj_remove_flag(s_pin_root, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_root, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_chip, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_ring, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_pin_root);
}

void muse_person_ui_set_pin_flow(uint16_t id, void (*done)(bool changed))
{
    const muse_person_rec_t *rec = NULL;
    for (int i = 0; i < muse_person_count(); i++) {
        const muse_person_rec_t *c = muse_person_at(i);
        if (c && c->id == id) {
            rec = c;
        }
    }
    s_pin_id = id;
    s_flow = rec && rec->pin_on ? FLOW_CHANGE : FLOW_SET;
    s_flow_stage = s_flow == FLOW_CHANGE ? 0 : 1;
    s_flow_done = done;
    s_state = UI_SETPIN;
    pin_parent(true);
    lv_label_set_text(s_pin_title, rec ? rec->name : "");
    pin_reset(s_flow_stage == 0 ? "輸入目前的 PIN" : "輸入新的 PIN");
    lv_obj_remove_flag(s_pin_root, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_root, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_chip, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_ring, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_pin_root);
}

void muse_person_ui_off_pin_flow(uint16_t id, void (*done)(bool changed))
{
    const muse_person_rec_t *rec = NULL;
    for (int i = 0; i < muse_person_count(); i++) {
        const muse_person_rec_t *c = muse_person_at(i);
        if (c && c->id == id) {
            rec = c;
        }
    }
    s_pin_id = id;
    s_flow = FLOW_OFF;
    s_flow_stage = 0;
    s_flow_done = done;
    s_state = UI_SETPIN;
    pin_parent(true);
    lv_label_set_text(s_pin_title, rec ? rec->name : "");
    pin_reset("輸入目前的 PIN");
    lv_obj_remove_flag(s_pin_root, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_root, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_chip, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_ring, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_pin_root);
}

/* ---- chip ---- */

static void on_chip(lv_event_t *e)
{
    (void)e;
    muse_person_end_session();
    show_picker();
}

static void chip_update(const muse_person_snapshot_t *s)
{
    int secs = (int)((s->remaining_ms + 999) / 1000);
    if (secs == s_chip_secs && !lv_obj_has_flag(s_chip, LV_OBJ_FLAG_HIDDEN)) {
        return;
    }
    s_chip_secs = secs;
    uint32_t color = 0x9CA3AF;
    if (!s->guest) {
        for (int i = 0; i < muse_person_count(); i++) {
            const muse_person_rec_t *r = muse_person_at(i);
            if (r && r->id == s->person_id) {
                color = r->color;
            }
        }
    }
    lv_label_set_text_fmt(s_chip_label, "%s %d", s->name, secs);
    lv_obj_set_style_text_color(s_chip_label,
                                lv_color_hex(secs <= 15 ? COLOR_BAD : COLOR_TEXT), 0);
    int64_t total = (int64_t)muse_person_timeout_s() * 1000;
    if (s->guest) {
        total = s->expires_ms - s->selected_ms;
    }
    int pct = total > 0 ? (int)(s->remaining_ms * 100 / total) : 0;
    lv_arc_set_value(s_chip_arc, pct);
    lv_obj_set_style_arc_color(s_chip_arc, lv_color_hex(secs <= 15 ? COLOR_BAD : color),
                               LV_PART_INDICATOR);
    lv_obj_remove_flag(s_chip, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_chip);
}

/* The identity ring follows the session: the person's colour, red and
 * pulsing in the last 15 s (with the chip's countdown). */
static void ring_update(const muse_person_snapshot_t *s)
{
    int secs = (int)((s->remaining_ms + 999) / 1000);
    uint32_t color = secs <= 15 ? COLOR_BAD : person_color(s->person_id);
    int pulse = secs <= 15 ? (int)((muse_person_now_ms() / 400) % 2) : 1;
    if (color != s_ring_color || pulse != s_ring_pulse ||
        lv_obj_has_flag(s_ring, LV_OBJ_FLAG_HIDDEN)) {
        s_ring_color = color;
        s_ring_pulse = pulse;
        lv_obj_set_style_arc_color(s_ring, lv_color_hex(color), LV_PART_INDICATOR);
        lv_obj_set_style_arc_opa(s_ring, pulse ? LV_OPA_COVER : LV_OPA_50, LV_PART_INDICATOR);
        lv_obj_remove_flag(s_ring, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(s_ring);
        if (!lv_obj_has_flag(s_chip, LV_OBJ_FLAG_HIDDEN)) {
            lv_obj_move_foreground(s_chip); /* the chip rides above the ring */
        }
    }
}

/* ---- build & tick ---- */

void muse_person_ui_build(lv_obj_t *parent, int w, int h, bool round, const lv_font_t *cjk_font)
{
    s_w = w;
    s_h = h;
    s_round = round;
    s_cjk = cjk_font;
    /* On the face tile, not the top layer: a horizontal swipe from the
     * picker pages to Settings/Status like one from the bare face. */
    s_parent = parent ? parent : lv_layer_top();
    lv_obj_t *top = s_parent;

    /* Picker: translucent, so the home's face animation keeps playing
     * underneath (the main animation is untouched). */
    s_root = lv_obj_create(top);
    lv_obj_remove_style_all(s_root);
    lv_obj_set_size(s_root, w, h);
    lv_obj_set_style_bg_color(s_root, lv_color_hex(COLOR_BG), 0);
    lv_obj_set_style_bg_opa(s_root, LV_OPA_60, 0);
    lv_obj_add_flag(s_root, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_HIDDEN | LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_remove_flag(s_root, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *title = make_label(s_root, s_cjk, COLOR_TEXT, "誰在用呢？");
    scale_label(title, 220);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, round ? 94 : 80);

    s_hint = make_label(s_root, s_cjk, COLOR_DIM, "點你的頭像");
    scale_label(s_hint, 130);
    lv_obj_align(s_hint, LV_ALIGN_TOP_MID, 0, round ? 142 : 126);

    s_grid = lv_obj_create(s_root);
    lv_obj_remove_style_all(s_grid);
    lv_obj_set_size(s_grid, w - (round ? 88 : 24), h - (round ? 208 : 172));
    lv_obj_align(s_grid, LV_ALIGN_TOP_MID, 0, round ? 168 : 154);
    lv_obj_set_flex_flow(s_grid, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_flex_align(s_grid, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(s_grid, 8, 0);
    lv_obj_set_style_pad_column(s_grid, 8, 0);
    lv_obj_set_scroll_dir(s_grid, LV_DIR_VER);
    /* Vertical drags scroll the tiles; horizontal ones page the tileview. */
    lv_obj_add_flag(s_grid, LV_OBJ_FLAG_GESTURE_BUBBLE | LV_OBJ_FLAG_SCROLL_CHAIN_HOR);

    /* PIN pad */
    s_pin_root = lv_obj_create(top);
    lv_obj_remove_style_all(s_pin_root);
    lv_obj_set_size(s_pin_root, w, h);
    lv_obj_set_style_bg_color(s_pin_root, lv_color_hex(COLOR_BG), 0);
    lv_obj_set_style_bg_opa(s_pin_root, LV_OPA_60, 0); /* the face plays on underneath */
    lv_obj_add_flag(s_pin_root, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_HIDDEN | LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_remove_flag(s_pin_root, LV_OBJ_FLAG_SCROLLABLE);

    s_pin_title = make_label(s_pin_root, s_cjk, COLOR_TEXT, "");
    scale_label(s_pin_title, 180);
    lv_obj_align(s_pin_title, LV_ALIGN_TOP_MID, 0, round ? 94 : 78);

    s_pin_msg = make_label(s_pin_root, s_cjk, COLOR_DIM, "");
    scale_label(s_pin_msg, 120);
    lv_obj_align(s_pin_msg, LV_ALIGN_TOP_MID, 0, round ? 136 : 120);

    lv_obj_t *dots = lv_obj_create(s_pin_root);
    s_dots_box = dots;
    lv_obj_remove_style_all(dots);
    lv_obj_set_size(dots, 140, 20);
    lv_obj_align(dots, LV_ALIGN_TOP_MID, 0, round ? 162 : 148);
    lv_obj_set_flex_flow(dots, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(dots, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_remove_flag(dots, LV_OBJ_FLAG_SCROLLABLE);
    for (int i = 0; i < MUSE_PERSON_PIN_DIGITS; i++) {
        s_dots[i] = lv_obj_create(dots);
        lv_obj_remove_style_all(s_dots[i]);
        lv_obj_set_size(s_dots[i], 16, 16);
        lv_obj_set_style_radius(s_dots[i], LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(s_dots[i], lv_color_hex(COLOR_CARD), 0);
        lv_obj_set_style_bg_opa(s_dots[i], LV_OPA_COVER, 0);
        lv_obj_set_style_border_color(s_dots[i], lv_color_hex(COLOR_DIM), 0);
        lv_obj_set_style_border_width(s_dots[i], 2, 0);
        lv_obj_remove_flag(s_dots[i], LV_OBJ_FLAG_CLICKABLE);
    }

    lv_obj_t *pad = lv_obj_create(s_pin_root);
    s_pad = pad;
    lv_obj_remove_style_all(pad);
    lv_obj_set_size(pad, 264, 226);
    lv_obj_align(pad, LV_ALIGN_TOP_MID, 0, round ? 188 : 178);
    lv_obj_set_flex_flow(pad, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_flex_align(pad, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(pad, 6, 0);
    lv_obj_set_style_pad_column(pad, 10, 0);
    lv_obj_remove_flag(pad, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(pad, LV_OBJ_FLAG_GESTURE_BUBBLE);
    static const char *const keys[12] = {"1", "2", "3", "4", "5", "6",
                                         "7", "8", "9", "clr", "0", "del"};
    for (int i = 0; i < 12; i++) {
        lv_obj_t *b = lv_button_create(pad);
        lv_obj_set_size(b, 80, 52);
        lv_obj_set_style_radius(b, 16, 0);
        lv_obj_set_style_bg_color(b, lv_color_hex(COLOR_CARD), 0);
        const char *txt = strcmp(keys[i], "clr") == 0 ? "清除"
                          : strcmp(keys[i], "del") == 0 ? "刪除"
                                                        : keys[i];
        lv_obj_t *l = make_label(b, strcmp(keys[i], "clr") == 0 || strcmp(keys[i], "del") == 0
                                        ? s_cjk
                                        : &lv_font_montserrat_28,
                                 COLOR_TEXT, txt);
        lv_obj_center(l);
        lv_obj_add_flag(b, LV_OBJ_FLAG_GESTURE_BUBBLE);
        lv_obj_set_user_data(b, (void *)keys[i]); /* the bench finds keys by it */
        lv_obj_add_event_cb(b, on_key, LV_EVENT_CLICKED, (void *)keys[i]);
    }

    lv_obj_t *back = lv_button_create(s_pin_root);
    s_pin_back = back;
    lv_obj_set_size(back, 120, 48);
    lv_obj_align(back, LV_ALIGN_BOTTOM_MID, 0, round ? -44 : -16); /* clear of the page dots */
    lv_obj_set_style_radius(back, 24, 0);
    lv_obj_set_style_bg_color(back, lv_color_hex(COLOR_CARD), 0);
    lv_obj_t *bl = make_label(back, s_cjk, COLOR_TEXT, "返回");
    scale_label(bl, 130);
    lv_obj_center(bl);
    lv_obj_add_flag(back, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_add_event_cb(back, on_pin_back, LV_EVENT_CLICKED, NULL);

    /* The identity ring: a thin full circle in the current person's
     * colour on the screen's edge, so the room can tell who is talking
     * to Muse. Not clickable; the chip rides above it. */
    s_ring = lv_arc_create(top);
    int ring_d = (w < h ? w : h) - 6;
    lv_obj_set_size(s_ring, ring_d, ring_d);
    lv_obj_center(s_ring);
    lv_arc_set_bg_angles(s_ring, 0, 360);
    lv_arc_set_range(s_ring, 0, 100);
    lv_arc_set_value(s_ring, 100);
    lv_obj_set_style_arc_width(s_ring, 5, LV_PART_MAIN);
    lv_obj_set_style_arc_width(s_ring, 5, LV_PART_INDICATOR);
    lv_obj_set_style_arc_opa(s_ring, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_remove_style(s_ring, NULL, LV_PART_KNOB);
    lv_obj_remove_flag(s_ring, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(s_ring, LV_OBJ_FLAG_HIDDEN);

    /* Current-person chip: the top row while a session runs (muse_ui
     * shifts its status/state/name rows below it). */
    s_chip_y = round ? 24 : 10;
    s_chip = lv_button_create(top);
    lv_obj_remove_style_all(s_chip);
    lv_obj_set_size(s_chip, 190, MUSE_PERSON_CHIP_H);
    lv_obj_align(s_chip, LV_ALIGN_TOP_MID, 0, s_chip_y);
    lv_obj_set_style_radius(s_chip, MUSE_PERSON_CHIP_H / 2, 0);
    lv_obj_set_style_bg_color(s_chip, lv_color_hex(COLOR_CARD), 0);
    lv_obj_set_style_bg_opa(s_chip, LV_OPA_90, 0);
    lv_obj_set_flex_flow(s_chip, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(s_chip, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(s_chip, 8, 0);
    lv_obj_add_flag(s_chip, LV_OBJ_FLAG_HIDDEN);
    s_chip_arc = lv_arc_create(s_chip);
    lv_obj_set_size(s_chip_arc, 24, 24);
    lv_arc_set_range(s_chip_arc, 0, 100);
    lv_arc_set_value(s_chip_arc, 100);
    lv_obj_set_style_arc_width(s_chip_arc, 5, LV_PART_MAIN);
    lv_obj_set_style_arc_width(s_chip_arc, 5, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(s_chip_arc, lv_color_hex(COLOR_CARD), LV_PART_MAIN);
    lv_obj_remove_style(s_chip_arc, NULL, LV_PART_KNOB);
    lv_obj_remove_flag(s_chip_arc, LV_OBJ_FLAG_CLICKABLE);
    s_chip_label = make_label(s_chip, s_cjk, COLOR_TEXT, "");
    lv_obj_add_flag(s_chip, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_add_event_cb(s_chip, on_chip, LV_EVENT_CLICKED, NULL);

    ESP_LOGI(TAG, "person picker UI built (%dx%d%s)", w, h, round ? " round" : "");
}

bool muse_person_ui_chip_visible(void)
{
    return s_chip && !lv_obj_has_flag(s_chip, LV_OBJ_FLAG_HIDDEN);
}

void muse_person_ui_set_chip_y(int y)
{
    s_chip_y = y;
    if (s_chip) {
        lv_obj_align(s_chip, LV_ALIGN_TOP_MID, 0, y);
    }
}

void muse_person_ui_tick(bool face)
{
    if (!s_root) {
        return;
    }
    if (muse_passcode_ui_locked_face()) {
        /* The lock owns the screen: no picker, no PIN pad, no chip, no
         * ring over it (and nobody gets selected while locked). The
         * stub returns false on builds without the passcode UI. */
        lv_obj_add_flag(s_root, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_pin_root, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_chip, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_ring, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    if (!muse_person_enabled()) {
        if (s_state != UI_HOME) {
            show_home();
        }
        lv_obj_add_flag(s_chip, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_ring, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    if (s_state == UI_SETPIN) {
        lv_obj_remove_flag(s_pin_root, LV_OBJ_FLAG_HIDDEN); /* back from a lock */
        return; /* Settings owns the pad until the flow ends */
    }
    if (s_state == UI_PIN && !face) {
        /* Swiped away to Settings/Status: back to the picker, as a
         * wake does, not a half-entered PIN. */
        s_state = UI_PICKER;
        s_shown_epoch = 0;
        lv_obj_add_flag(s_pin_root, LV_OBJ_FLAG_HIDDEN);
    }
    if (s_state == UI_PIN && !muse_state_asleep()) {
        int64_t left = muse_person_pin_lock_ms(s_pin_id);
        if (left > 0) {
            char buf[64];
            snprintf(buf, sizeof(buf), "先等 %d 秒喔", (int)((left + 999) / 1000));
            pin_msg(buf, true);
        }
        return; /* the pad owns the screen until the PIN lands or backs out */
    }
    if (muse_state_asleep()) {
        if (s_state == UI_PIN) {
            s_state = UI_PICKER; /* a wake shows the picker, not a half PIN */
            s_shown_epoch = 0;
            lv_obj_add_flag(s_pin_root, LV_OBJ_FLAG_HIDDEN);
        }
        return;
    }
    muse_person_snapshot_t s;
    muse_person_current(&s);
    bool asked = muse_person_picker_requested();
    if (!s.person_id || asked) {
        if (!face && !asked) {
            /* In Settings or Status: the picker waits for the home tile. */
            lv_obj_add_flag(s_root, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(s_chip, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(s_ring, LV_OBJ_FLAG_HIDDEN);
            return;
        }
        if (s_state != UI_PICKER || s_shown_epoch != s.epoch ||
            s_shown_rev != muse_person_roster_rev() ||
            lv_obj_has_flag(s_root, LV_OBJ_FLAG_HIDDEN)) {
            s_shown_epoch = s.epoch;
            show_picker(); /* rebuilds the tiles (roster_rev included) */
        }
        return;
    }
    if (s_state != UI_HOME) {
        show_home();
    }
    if (face) {
        ring_update(&s); /* under the chip, which moves itself forward */
        chip_update(&s);
    } else {
        lv_obj_add_flag(s_chip, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_ring, LV_OBJ_FLAG_HIDDEN);
    }
}

bool muse_person_ui_covering(void)
{
    bool picker = s_root && s_state == UI_PICKER && !lv_obj_has_flag(s_root, LV_OBJ_FLAG_HIDDEN);
    bool pin = s_pin_root && (s_state == UI_PIN || s_state == UI_SETPIN) &&
               !lv_obj_has_flag(s_pin_root, LV_OBJ_FLAG_HIDDEN);
    return picker || pin;
}

const lv_font_t *muse_person_ui_name_font(void)
{
    return s_cjk;
}

const char *muse_person_ui_page_name(void)
{
    if (!s_root) {
        return NULL;
    }
    switch (s_state) {
    case UI_PICKER:
        return "picker";
    case UI_PIN:
        return "pin";
    case UI_SETPIN:
        return "set-pin";
    default:
        return NULL;
    }
}

bool muse_person_ui_bench_point(const char *what, muse_touch_gesture_t *g)
{
    if (!s_root || !what) {
        return false;
    }
    if (strcmp(what, "chip") == 0) {
        return muse_touch_tap_obj(s_chip, MUSE_TOUCH_TAP_MS, g);
    }
    if (strncmp(what, "pin.", 4) == 0) {
        const char *key = what + 4;
        if (strcmp(key, "back") == 0) {
            return muse_touch_tap_obj(s_pin_back, MUSE_TOUCH_TAP_MS, g);
        }
        uint32_t n = lv_obj_get_child_count(s_pad);
        for (uint32_t i = 0; i < n; i++) {
            lv_obj_t *b = lv_obj_get_child(s_pad, i);
            const char *k = lv_obj_get_user_data(b);
            if (k && strcmp(k, key) == 0) {
                return muse_touch_tap_obj(b, MUSE_TOUCH_TAP_MS, g);
            }
        }
        return false;
    }
    char *end = NULL;
    long id = strtol(what, &end, 10);
    if (!end || *end || id < 1 || id > 0xFFFF) {
        return false;
    }
    uint32_t n = lv_obj_get_child_count(s_grid);
    for (uint32_t i = 0; i < n; i++) {
        lv_obj_t *tile = lv_obj_get_child(s_grid, i);
        if ((long)(uintptr_t)lv_obj_get_user_data(tile) == id) {
            lv_obj_update_layout(tile);
            return muse_touch_tap_obj(tile, MUSE_TOUCH_TAP_MS, g);
        }
    }
    return false;
}

#endif /* CONFIG_MUSE_PERSON_PICKER */
