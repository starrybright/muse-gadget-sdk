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
 * The person picker on the gadget (CONFIG_MUSE_PERSON_PICKER): the ESP
 * side of muse_person_core.h. The store is the "persons" blob in the
 * settings namespace, seeded from the CONFIG_MUSE_PERSON*_NAME defaults
 * on first boot; Settings > People edits it afterwards.
 *
 * Threading: the core state sits behind a spinlock; every entry point
 * here is safe from the LVGL, voice and session tasks. Saving happens
 * outside the lock.
 */

#include <stdbool.h>
#include <stdint.h>

#include "muse_person_core.h"

#if CONFIG_MUSE_PERSON_PICKER
#include "cJSON.h"
#else
struct cJSON; /* the stub below needs no cJSON (host tests build without it) */
#endif

#ifdef __cplusplus
extern "C" {
#endif

#if CONFIG_MUSE_PERSON_PICKER

/* Once, before the UI and voice tasks (muse_app.c). */
void muse_person_start(void);

int64_t muse_person_now_ms(void);
bool muse_person_enabled(void);
bool muse_person_guest_on(void);
uint16_t muse_person_timeout_s(void);
int muse_person_count(void);
/* The stored people in picker order (index 0..count-1); NULL past the end.
 * The pointer stays valid; copy what a screen keeps. */
const muse_person_rec_t *muse_person_at(int index);

/* May a talk press start a turn now? */
bool muse_person_may_talk(void);
/* A turn started: restart the idle clock. */
void muse_person_note_activity(void);
/* Ends the session now (switch, profile.clear). */
void muse_person_end_session(void);
/* Asks the UI to show the picker (a gated press, profile.clear). */
void muse_person_request_picker(void);
bool muse_person_picker_requested(void);
void muse_person_picker_shown(void);

muse_person_result_t muse_person_pick(uint16_t id);
muse_person_result_t muse_person_enter_pin(uint16_t id, const char *digits);
/* Checks a PIN without starting a session (Settings flows). */
muse_person_result_t muse_person_verify_pin(uint16_t id, const char *digits);
int64_t muse_person_pin_lock_ms(uint16_t id);
bool muse_person_set_pin_now(uint16_t id, const char *digits);
void muse_person_turn_pin_off(uint16_t id);

/* The roster revision (core): screens rebuild when it moves. */
uint32_t muse_person_roster_rev(void);
/* Adds a person with the smallest free id; 0 when full or the name
 * doesn't fit. Colour and symbol follow the id's slot. */
uint16_t muse_person_add(const char *name);
bool muse_person_remove_person(uint16_t id);
bool muse_person_rename(uint16_t id, const char *name);
bool muse_person_set_age(uint16_t id, uint8_t age_band);
bool muse_person_cycle_color(uint16_t id);
bool muse_person_cycle_symbol(uint16_t id);

void muse_person_set_picker_enabled(bool on);
void muse_person_set_guest_enabled(bool on);
void muse_person_set_idle_timeout(uint16_t timeout_s);

/* Expiry and saving; call every UI frame (lit or dark). */
void muse_person_tick_now(void);

void muse_person_current(muse_person_snapshot_t *out);

/* profile.get / profile.list / profile.clear for on_ws_command (app.c);
 * NULL when the command isn't one of these. */
cJSON *muse_person_command(const char *command, cJSON *params);

#else

static inline void muse_person_start(void) {}
static inline bool muse_person_may_talk(void) { return true; }
static inline void muse_person_note_activity(void) {}
static inline void muse_person_request_picker(void) {}
static inline void muse_person_tick_now(void) {}
static inline struct cJSON *muse_person_command(const char *command, struct cJSON *params)
{
    (void)command;
    (void)params;
    return NULL;
}

#endif

#ifdef __cplusplus
}
#endif
