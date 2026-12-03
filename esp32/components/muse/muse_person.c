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

#include "muse_person.h"

#if CONFIG_MUSE_PERSON_PICKER

#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "muse_state.h"
#include "muse_voice.h"
#include "nvs.h"
#include "psa/crypto.h"
#include "secure_random.h"

#define NS "muse" /* muse_settings.c's namespace */
#define KEY "persons"

static const char *TAG = "muse_person";

static muse_person_t s_person;
/* A mutex, not a spinlock: PIN checks hash inside it (PSA may allocate),
 * and every caller is a task (LVGL, voice, session), never an ISR. */
static SemaphoreHandle_t s_mux;

static void lock(void)
{
    if (s_mux) {
        xSemaphoreTake(s_mux, portMAX_DELAY);
    }
}

static void unlock(void)
{
    if (s_mux) {
        xSemaphoreGive(s_mux);
    }
}
static bool s_picker_requested;

int64_t muse_person_now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

static bool platform_sha256(const uint8_t *data, size_t len, uint8_t out[32])
{
    size_t got = 0;
    if (psa_crypto_init() != PSA_SUCCESS ||
        psa_hash_compute(PSA_ALG_SHA_256, data, len, out, 32, &got) != PSA_SUCCESS || got != 32) {
        ESP_LOGE(TAG, "SHA-256 failed"); /* no PIN is set, and no PIN is right */
        return false;
    }
    return true;
}

static bool platform_salt(uint8_t salt[MUSE_PERSON_SALT_LEN])
{
    return secure_random(salt, MUSE_PERSON_SALT_LEN);
}

static bool store_save(const muse_person_store_t *store)
{
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) {
        return false;
    }
    esp_err_t err = nvs_set_blob(h, KEY, store, sizeof(*store));
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "store: %s", esp_err_to_name(err));
    }
    return err == ESP_OK;
}

/* Saves if the core marked the store dirty. Call with the lock held for
 * the copy; the write itself runs after it. */
static void save_if_dirty_locked(muse_person_store_t *copy, bool *save)
{
    *save = s_person.dirty;
    if (*save) {
        *copy = s_person.store;
        s_person.dirty = false;
    }
}

static void finish_save(const muse_person_store_t *copy, bool save)
{
    if (save && !store_save(copy)) {
        lock();
        s_person.dirty = true; /* try again on the next tick */
        unlock();
    }
}

static bool store_load(muse_person_store_t *store)
{
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) {
        return false;
    }
    size_t n = sizeof(*store);
    esp_err_t err = nvs_get_blob(h, KEY, store, &n);
    nvs_close(h);
    return err == ESP_OK && n == sizeof(*store) && muse_person_store_valid(store);
}

static void seed_defaults(void)
{
    static const char *const names[4] = {
        CONFIG_MUSE_PERSON1_NAME, CONFIG_MUSE_PERSON2_NAME,
        CONFIG_MUSE_PERSON3_NAME, CONFIG_MUSE_PERSON4_NAME,
    };
    static const uint32_t colors[4] = {0x38BDF8, 0xF472B6, 0xFACC15, 0x4ADE80};
    muse_person_init(&s_person, NULL);
    s_person.store.enabled = 1;
    s_person.store.guest_on = CONFIG_MUSE_PERSON_GUEST ? 1 : 0;
    s_person.store.timeout_s = CONFIG_MUSE_PERSON_TIMEOUT_S;
    s_person.store.guest_timeout_s = CONFIG_MUSE_PERSON_GUEST_TIMEOUT_S;
    for (int i = 0; i < 4; i++) {
        if (!names[i][0]) {
            continue;
        }
        bool parent = CONFIG_MUSE_PERSON_PARENT_ID == i + 1;
        muse_person_put(&s_person, (uint16_t)(i + 1), names[i], colors[i],
                        (uint8_t)(i % 4),
                        parent ? MUSE_PERSON_AGE_PARENT : MUSE_PERSON_AGE_ELEMENTARY, parent);
    }
    s_person.dirty = true;
}

void muse_person_start(void)
{
    s_mux = xSemaphoreCreateMutex();
    muse_person_store_t store;
    if (store_load(&store)) {
        muse_person_init(&s_person, &store);
    } else {
        seed_defaults();
        muse_person_store_t copy;
        bool save;
        save_if_dirty_locked(&copy, &save);
        finish_save(&copy, save);
    }
    ESP_LOGI(TAG, "person picker %s, %d people", s_person.store.enabled ? "on" : "off",
             s_person.store.count);
}

bool muse_person_enabled(void)
{
    lock();
    bool on = s_person.store.enabled != 0;
    unlock();
    return on;
}

bool muse_person_guest_on(void)
{
    lock();
    bool on = s_person.store.guest_on != 0;
    unlock();
    return on;
}

uint16_t muse_person_timeout_s(void)
{
    lock();
    uint16_t s = s_person.store.timeout_s;
    unlock();
    return s;
}

int muse_person_count(void)
{
    lock();
    int n = s_person.store.count;
    unlock();
    return n;
}

const muse_person_rec_t *muse_person_at(int index)
{
    /* The records never move or shrink in v1 (put only appends/replaces),
     * so the pointer stays valid for a screen's lifetime. */
    lock();
    const muse_person_rec_t *r =
        index >= 0 && index < s_person.store.count ? &s_person.store.people[index] : NULL;
    unlock();
    return r;
}

bool muse_person_may_talk(void)
{
    lock();
    bool ok = muse_person_talk_allowed(&s_person, muse_person_now_ms());
    unlock();
    return ok;
}

void muse_person_note_activity(void)
{
    lock();
    muse_person_activity(&s_person, muse_person_now_ms());
    unlock();
}

void muse_person_end_session(void)
{
    lock();
    muse_person_clear(&s_person);
    unlock();
}

void muse_person_request_picker(void)
{
    lock();
    s_picker_requested = true;
    unlock();
}

bool muse_person_picker_requested(void)
{
    lock();
    bool r = s_picker_requested;
    unlock();
    return r;
}

void muse_person_picker_shown(void)
{
    lock();
    s_picker_requested = false;
    unlock();
}

muse_person_result_t muse_person_pick(uint16_t id)
{
    lock();
    muse_person_result_t r = muse_person_select(&s_person, id, muse_person_now_ms());
    unlock();
    return r;
}

muse_person_result_t muse_person_enter_pin(uint16_t id, const char *digits)
{
    muse_person_store_t copy;
    bool save;
    lock();
    muse_person_result_t r =
        muse_person_try_pin(&s_person, id, digits, muse_person_now_ms(), platform_sha256);
    save_if_dirty_locked(&copy, &save);
    unlock();
    finish_save(&copy, save);
    return r;
}

muse_person_result_t muse_person_verify_pin(uint16_t id, const char *digits)
{
    muse_person_store_t copy;
    bool save;
    lock();
    muse_person_result_t r =
        muse_person_check_pin(&s_person, id, digits, muse_person_now_ms(), platform_sha256);
    save_if_dirty_locked(&copy, &save);
    unlock();
    finish_save(&copy, save);
    return r;
}

int64_t muse_person_pin_lock_ms(uint16_t id)
{
    lock();
    int64_t left = muse_person_lock_remaining_ms(&s_person, id, muse_person_now_ms());
    unlock();
    return left;
}

bool muse_person_set_pin_now(uint16_t id, const char *digits)
{
    muse_person_store_t copy;
    bool save;
    lock();
    bool ok = muse_person_set_pin(&s_person, id, digits, platform_sha256, platform_salt);
    save_if_dirty_locked(&copy, &save);
    unlock();
    finish_save(&copy, save);
    return ok;
}

void muse_person_turn_pin_off(uint16_t id)
{
    muse_person_store_t copy;
    bool save;
    lock();
    muse_person_clear_pin(&s_person, id);
    save_if_dirty_locked(&copy, &save);
    unlock();
    finish_save(&copy, save);
}

/* ---- roster editing (Settings > People, profile.rename) ---- */

static const uint32_t PALETTE[8] = {0x38BDF8, 0xF472B6, 0xFACC15, 0x4ADE80,
                                    0xA78BFA, 0xFB923C, 0xF87171, 0x2DD4BF};

uint32_t muse_person_roster_rev(void)
{
    lock();
    uint32_t rev = s_person.roster_rev;
    unlock();
    return rev;
}

uint16_t muse_person_add(const char *name)
{
    muse_person_store_t copy;
    bool save;
    lock();
    uint16_t id = muse_person_next_id(&s_person);
    bool ok = id && muse_person_put(&s_person, id, name, PALETTE[(id - 1) % 8],
                                    (uint8_t)(id % 4), MUSE_PERSON_AGE_ELEMENTARY, false);
    save_if_dirty_locked(&copy, &save);
    unlock();
    finish_save(&copy, save);
    return ok ? id : 0;
}

bool muse_person_remove_person(uint16_t id)
{
    muse_person_store_t copy;
    bool save;
    lock();
    bool ok = muse_person_remove(&s_person, id);
    save_if_dirty_locked(&copy, &save);
    unlock();
    finish_save(&copy, save);
    return ok;
}

/* Re-puts a person with one field changed (the PIN record rides along). */
static bool update_person(uint16_t id, const char *name, uint32_t color, uint8_t symbol,
                          uint8_t age_band)
{
    muse_person_store_t copy;
    bool save;
    lock();
    const muse_person_rec_t *r = muse_person_find(&s_person, id);
    bool ok = r && muse_person_put(&s_person, id, name ? name : r->name,
                                   color ? color : r->color,
                                   symbol == 0xFF ? r->symbol : symbol,
                                   age_band == 0xFF ? r->age_band : age_band,
                                   (age_band == 0xFF ? r->age_band : age_band) ==
                                       MUSE_PERSON_AGE_PARENT);
    save_if_dirty_locked(&copy, &save);
    unlock();
    finish_save(&copy, save);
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
    if (age_band > MUSE_PERSON_AGE_TEEN) {
        return false;
    }
    return update_person(id, NULL, 0, 0xFF, age_band);
}

bool muse_person_cycle_color(uint16_t id)
{
    lock();
    const muse_person_rec_t *r = muse_person_find(&s_person, id);
    uint32_t next = PALETTE[0];
    if (r) {
        for (int i = 0; i < 8; i++) {
            if (PALETTE[i] == r->color) {
                next = PALETTE[(i + 1) % 8];
            }
        }
    }
    unlock();
    return r && update_person(id, NULL, next, 0xFF, 0xFF);
}

bool muse_person_cycle_symbol(uint16_t id)
{
    lock();
    const muse_person_rec_t *r = muse_person_find(&s_person, id);
    uint8_t next = r ? (uint8_t)((r->symbol + 1) % 4) : 0;
    unlock();
    return r && update_person(id, NULL, 0, next, 0xFF);
}

void muse_person_set_picker_enabled(bool on)
{
    muse_person_store_t copy;
    bool save;
    lock();
    muse_person_set_enabled(&s_person, on);
    save_if_dirty_locked(&copy, &save);
    unlock();
    finish_save(&copy, save);
}

void muse_person_set_guest_enabled(bool on)
{
    muse_person_store_t copy;
    bool save;
    lock();
    muse_person_set_guest(&s_person, on);
    save_if_dirty_locked(&copy, &save);
    unlock();
    finish_save(&copy, save);
}

void muse_person_set_idle_timeout(uint16_t timeout_s)
{
    muse_person_store_t copy;
    bool save;
    lock();
    muse_person_set_timeout(&s_person, timeout_s);
    save_if_dirty_locked(&copy, &save);
    unlock();
    finish_save(&copy, save);
}

void muse_person_tick_now(void)
{
    muse_mode_t mode = muse_state_mode(NULL);
    bool busy = mode == MUSE_MODE_LISTENING || mode == MUSE_MODE_THINKING ||
                mode == MUSE_MODE_SPEAKING || muse_voice_in_call();
    muse_person_store_t copy;
    bool save;
    lock();
    bool expired = muse_person_tick(&s_person, muse_person_now_ms(), busy);
    save_if_dirty_locked(&copy, &save);
    unlock();
    finish_save(&copy, save);
    if (expired) {
        ESP_LOGI(TAG, "session expired");
    }
}

void muse_person_current(muse_person_snapshot_t *out)
{
    lock();
    muse_person_snapshot(&s_person, muse_person_now_ms(), out);
    unlock();
}

/* ---- profile.* commands (on_ws_command) ---- */

static cJSON *snapshot_json(const muse_person_snapshot_t *s)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "enabled", s->enabled);
    cJSON_AddNumberToObject(o, "person_id", s->person_id);
    cJSON_AddStringToObject(o, "name", s->name);
    cJSON_AddNumberToObject(o, "epoch", s->epoch);
    cJSON_AddBoolToObject(o, "guest", s->guest);
    cJSON_AddNumberToObject(o, "selected_ms", (double)s->selected_ms);
    cJSON_AddNumberToObject(o, "expires_ms", (double)s->expires_ms);
    cJSON_AddNumberToObject(o, "remaining_ms", (double)s->remaining_ms);
    return o;
}

cJSON *muse_person_command(const char *command, cJSON *params)
{
    if (strcmp(command, "profile.get") == 0) {
        muse_person_snapshot_t s;
        muse_person_current(&s);
        return snapshot_json(&s);
    }
    if (strcmp(command, "profile.list") == 0) {
        cJSON *o = cJSON_CreateObject();
        cJSON_AddBoolToObject(o, "enabled", muse_person_enabled());
        cJSON_AddBoolToObject(o, "guest_on", muse_person_guest_on());
        cJSON_AddNumberToObject(o, "timeout_s", muse_person_timeout_s());
        cJSON *people = cJSON_AddArrayToObject(o, "people");
        int n = muse_person_count();
        for (int i = 0; i < n; i++) {
            const muse_person_rec_t *r = muse_person_at(i);
            if (!r) {
                continue;
            }
            cJSON *p = cJSON_CreateObject();
            cJSON_AddNumberToObject(p, "person_id", r->id);
            cJSON_AddStringToObject(p, "name", r->name);
            cJSON_AddNumberToObject(p, "age_band", r->age_band);
            cJSON_AddBoolToObject(p, "parent", (r->flags & MUSE_PERSON_FLAG_PARENT) != 0);
            cJSON_AddBoolToObject(p, "pin_on", r->pin_on != 0);
            cJSON_AddItemToArray(people, p);
        }
        return o;
    }
    if (strcmp(command, "profile.clear") == 0) {
        muse_person_end_session();
        muse_person_request_picker();
        muse_person_snapshot_t s;
        muse_person_current(&s);
        cJSON *o = snapshot_json(&s);
        cJSON_AddBoolToObject(o, "ok", true);
        return o;
    }
    if (strcmp(command, "profile.rename") == 0) {
        cJSON *o = cJSON_CreateObject();
        cJSON *id_item = params ? cJSON_GetObjectItem(params, "person_id") : NULL;
        cJSON *name_item = params ? cJSON_GetObjectItem(params, "name") : NULL;
        bool id_ok = cJSON_IsNumber(id_item) && id_item->valuedouble == id_item->valueint &&
                     id_item->valueint >= 1 && id_item->valueint <= MUSE_PERSON_MAX;
        if (!id_ok || !cJSON_IsString(name_item) || !name_item->valuestring) {
            cJSON_AddBoolToObject(o, "ok", false);
            cJSON_AddStringToObject(o, "error", "person_id (integer) and name (string) are required");
            return o;
        }
        uint16_t id = (uint16_t)id_item->valueint;
        if (!muse_person_rename(id, name_item->valuestring)) {
            cJSON_AddBoolToObject(o, "ok", false);
            cJSON_AddStringToObject(o, "error", "no such person, or the name is empty or over 24 bytes");
            return o;
        }
        cJSON_AddBoolToObject(o, "ok", true);
        cJSON_AddNumberToObject(o, "person_id", id);
        cJSON_AddStringToObject(o, "name", name_item->valuestring);
        return o;
    }
    return NULL;
}

#endif /* CONFIG_MUSE_PERSON_PICKER */
