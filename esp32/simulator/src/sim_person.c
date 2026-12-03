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

/*
 * The person picker's platform in the simulator (muse_person.h): the
 * roster in RAM, seeded with three people (小晴's PIN is 1234), the
 * passcode's desktop SHA-256 and a fixed salt so renders repeat. The
 * gadget's is muse_person.c (NVS, PSA, the RNG).
 */

#include <string.h>

#include "sdkconfig.h" /* CONFIG_MUSE_PERSON_PICKER for muse_person.h */
#include "esp_timer.h"
#include "muse_passcode.h"
#include "muse_person.h"
#include "muse_state.h"
#include "muse_voice.h"

static muse_person_t s_person;
static bool s_picker_requested;

static const uint32_t PALETTE[8] = {0x38BDF8, 0xF472B6, 0xFACC15, 0x4ADE80,
                                    0xA78BFA, 0xFB923C, 0xF87171, 0x2DD4BF};

int64_t muse_person_now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

void muse_person_start(void)
{
    muse_person_init(&s_person, NULL);
    s_person.store.enabled = 1;
    s_person.store.guest_on = 1;
    s_person.store.timeout_s = 180;
    s_person.store.guest_timeout_s = 60;
    muse_person_put(&s_person, 1, "小宇", PALETTE[0], MUSE_PERSON_SYM_CIRCLE,
                    MUSE_PERSON_AGE_ELEMENTARY, false);
    muse_person_put(&s_person, 2, "小晴", PALETTE[1], MUSE_PERSON_SYM_TRIANGLE,
                    MUSE_PERSON_AGE_ELEMENTARY, false);
    muse_person_put(&s_person, 3, "爸爸", PALETTE[2], MUSE_PERSON_SYM_SQUARE,
                    MUSE_PERSON_AGE_PARENT, true);
    muse_person_set_pin(&s_person, 2, "1234", muse_passcode_platform_sha256,
                        muse_passcode_platform_salt);
    s_person.dirty = false;
}

bool muse_person_enabled(void)
{
    return s_person.store.enabled != 0;
}

bool muse_person_guest_on(void)
{
    return s_person.store.guest_on != 0;
}

uint16_t muse_person_timeout_s(void)
{
    return s_person.store.timeout_s;
}

int muse_person_count(void)
{
    return s_person.store.count;
}

const muse_person_rec_t *muse_person_at(int index)
{
    return index >= 0 && index < s_person.store.count ? &s_person.store.people[index] : NULL;
}

bool muse_person_may_talk(void)
{
    return muse_person_talk_allowed(&s_person, muse_person_now_ms());
}

void muse_person_note_activity(void)
{
    muse_person_activity(&s_person, muse_person_now_ms());
}

void muse_person_end_session(void)
{
    muse_person_clear(&s_person);
}

void muse_person_request_picker(void)
{
    s_picker_requested = true;
}

bool muse_person_picker_requested(void)
{
    return s_picker_requested;
}

void muse_person_picker_shown(void)
{
    s_picker_requested = false;
}

muse_person_result_t muse_person_pick(uint16_t id)
{
    return muse_person_select(&s_person, id, muse_person_now_ms());
}

muse_person_result_t muse_person_enter_pin(uint16_t id, const char *digits)
{
    muse_person_result_t r = muse_person_try_pin(&s_person, id, digits, muse_person_now_ms(),
                                                 muse_passcode_platform_sha256);
    s_person.dirty = false;
    return r;
}

muse_person_result_t muse_person_verify_pin(uint16_t id, const char *digits)
{
    muse_person_result_t r = muse_person_check_pin(&s_person, id, digits, muse_person_now_ms(),
                                                   muse_passcode_platform_sha256);
    s_person.dirty = false;
    return r;
}

int64_t muse_person_pin_lock_ms(uint16_t id)
{
    return muse_person_lock_remaining_ms(&s_person, id, muse_person_now_ms());
}

bool muse_person_set_pin_now(uint16_t id, const char *digits)
{
    bool ok = muse_person_set_pin(&s_person, id, digits, muse_passcode_platform_sha256,
                                  muse_passcode_platform_salt);
    s_person.dirty = false;
    return ok;
}

void muse_person_turn_pin_off(uint16_t id)
{
    muse_person_clear_pin(&s_person, id);
    s_person.dirty = false;
}

uint32_t muse_person_roster_rev(void)
{
    return s_person.roster_rev;
}

uint16_t muse_person_add(const char *name)
{
    uint16_t id = muse_person_next_id(&s_person);
    bool ok = id && muse_person_put(&s_person, id, name, PALETTE[(id - 1) % 8],
                                    (uint8_t)(id % 4), MUSE_PERSON_AGE_ELEMENTARY, false);
    s_person.dirty = false;
    return ok ? id : 0;
}

bool muse_person_remove_person(uint16_t id)
{
    bool ok = muse_person_remove(&s_person, id);
    s_person.dirty = false;
    return ok;
}

static bool update_person(uint16_t id, const char *name, uint32_t color, uint8_t symbol,
                          uint8_t age_band)
{
    const muse_person_rec_t *r = muse_person_find(&s_person, id);
    bool ok = r && muse_person_put(&s_person, id, name ? name : r->name,
                                   color ? color : r->color,
                                   symbol == 0xFF ? r->symbol : symbol,
                                   age_band == 0xFF ? r->age_band : age_band,
                                   (age_band == 0xFF ? r->age_band : age_band) ==
                                       MUSE_PERSON_AGE_PARENT);
    s_person.dirty = false;
    return ok;
}

bool muse_person_rename(uint16_t id, const char *name)
{
    if (!name || !name[0] || strlen(name) > MUSE_PERSON_NAME_MAX) {
        return false;
    }
    return update_person(id, name, 0, 0xFF, 0xFF);
}

bool muse_person_set_age(uint16_t id, uint8_t age_band)
{
    return age_band <= MUSE_PERSON_AGE_TEEN && update_person(id, NULL, 0, 0xFF, age_band);
}

bool muse_person_cycle_color(uint16_t id)
{
    const muse_person_rec_t *r = muse_person_find(&s_person, id);
    uint32_t next = PALETTE[0];
    if (r) {
        for (int i = 0; i < 8; i++) {
            if (PALETTE[i] == r->color) {
                next = PALETTE[(i + 1) % 8];
            }
        }
    }
    return r && update_person(id, NULL, next, 0xFF, 0xFF);
}

bool muse_person_cycle_symbol(uint16_t id)
{
    const muse_person_rec_t *r = muse_person_find(&s_person, id);
    return r && update_person(id, NULL, 0, (uint8_t)((r->symbol + 1) % 4), 0xFF);
}

void muse_person_set_picker_enabled(bool on)
{
    muse_person_set_enabled(&s_person, on);
    s_person.dirty = false;
}

void muse_person_set_guest_enabled(bool on)
{
    muse_person_set_guest(&s_person, on);
    s_person.dirty = false;
}

void muse_person_set_idle_timeout(uint16_t timeout_s)
{
    muse_person_set_timeout(&s_person, timeout_s);
    s_person.dirty = false;
}

void muse_person_tick_now(void)
{
    muse_mode_t mode = muse_state_mode(NULL);
    bool busy = mode == MUSE_MODE_LISTENING || mode == MUSE_MODE_THINKING ||
                mode == MUSE_MODE_SPEAKING || muse_voice_in_call();
    muse_person_tick(&s_person, muse_person_now_ms(), busy);
    s_person.dirty = false;
}

void muse_person_current(muse_person_snapshot_t *out)
{
    muse_person_snapshot(&s_person, muse_person_now_ms(), out);
}

cJSON *muse_person_command(const char *command, cJSON *params)
{
    (void)command;
    (void)params;
    return NULL; /* the simulator has no Link session to answer */
}
