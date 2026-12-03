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

#pragma once

/*
 * The person picker's screens: the picker (a tile per person, colour +
 * symbol + name), the PIN pad, and the current-person chip on the home
 * (tap it to switch). On the top layer under the pairing card and the
 * sleep cover, like the passcode screens. All on the LVGL task.
 */

#include <stdbool.h>
#include <stdint.h>

#include "lvgl.h"
#include "muse_touch.h"

#ifdef __cplusplus
extern "C" {
#endif

#if CONFIG_MUSE_PERSON_PICKER

/* Once, from muse_ui.c's overlays. parent is the face tile: the
 * picker, PIN pad, chip and ring live on it, so a horizontal swipe
 * pages to Settings/Status exactly as it does from the bare face
 * (Settings' PIN flows borrow the pad onto the top layer). cjk_font
 * draws names (the caption font, whose fallback carries CJK); it is
 * scaled up for the tiles. */
void muse_person_ui_build(lv_obj_t *parent, int w, int h, bool round, const lv_font_t *cjk_font);

/* Every lit frame, before anything is drawn: the picker follows the
 * session (nobody selected, a gated press, profile.clear), the chip
 * counts the session down. face: the home's tile is the one on show;
 * off it (Settings, Status) the picker and chip stay out of the way
 * unless a gated press or profile.clear asked for the picker. */
void muse_person_ui_tick(bool face);

/* The current-user chip's height: muse_ui shifts its top rows down by
 * this + 6 while the chip shows, so the chip owns the top row. */
#define MUSE_PERSON_CHIP_H 32
/* The chip is on show now (muse_ui moves its status/state/name rows). */
bool muse_person_ui_chip_visible(void);
/* Where the chip sits (TOP_MID y): 24 by default; muse_ui puts it under
 * the v1.0 home's date line there, clear of its top row and time. */
void muse_person_ui_set_chip_y(int y);

/* A picker or PIN screen covers the panel: drawn files and the home's
 * buttons are held back, as on the locked face. */
bool muse_person_ui_covering(void);

/* Settings > People PIN flows over the pad; done(true) once the PIN
 * changed, done(false) if it was left. */
void muse_person_ui_set_pin_flow(uint16_t id, void (*done)(bool changed));
void muse_person_ui_off_pin_flow(uint16_t id, void (*done)(bool changed));

/* The font names are drawn in (Settings rows reuse it). */
const lv_font_t *muse_person_ui_name_font(void);

/* What's on show for the bench (muse_ui_page_name): "picker", "pin",
 * "set-pin", or NULL. */
const char *muse_person_ui_page_name(void);
/* Bench: where a picker control is (tap=person.<what>): person.<id> (a
 * tile), person.pin.<digit|clr|del|back>, person.chip. LVGL task. */
bool muse_person_ui_bench_point(const char *what, muse_touch_gesture_t *g);

#else

static inline void muse_person_ui_build(lv_obj_t *parent, int w, int h, bool round,
                                        const lv_font_t *cjk_font)
{
    (void)parent;
    (void)w;
    (void)h;
    (void)round;
    (void)cjk_font;
}
static inline void muse_person_ui_tick(bool face) { (void)face; }
static inline bool muse_person_ui_chip_visible(void) { return false; }
static inline void muse_person_ui_set_chip_y(int y) { (void)y; }
static inline bool muse_person_ui_covering(void) { return false; }
static inline const char *muse_person_ui_page_name(void) { return NULL; }
static inline bool muse_person_ui_bench_point(const char *what, muse_touch_gesture_t *g)
{
    (void)what;
    (void)g;
    return false;
}

#endif

#ifdef __cplusplus
}
#endif
