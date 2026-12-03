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

#include "muse_person_core.h"

#include <string.h>

static int index_of(const muse_person_t *p, uint16_t id)
{
    for (int i = 0; i < p->store.count && i < MUSE_PERSON_MAX; i++) {
        if (p->store.people[i].id == id) {
            return i;
        }
    }
    return -1;
}

static int64_t timeout_ms(const muse_person_t *p, uint16_t id)
{
    uint16_t s = id == MUSE_PERSON_GUEST_ID ? p->store.guest_timeout_s : p->store.timeout_s;
    return (int64_t)s * 1000;
}

static void start_session(muse_person_t *p, uint16_t id, int64_t now_ms)
{
    p->current_id = id;
    p->epoch++;
    p->selected_ms = now_ms;
    p->activity_ms = now_ms;
    p->expires_ms = now_ms + timeout_ms(p, id);
}

static bool digits_ok(const char *digits)
{
    if (!digits) {
        return false;
    }
    for (int i = 0; i < MUSE_PERSON_PIN_DIGITS; i++) {
        if (digits[i] < '0' || digits[i] > '9') {
            return false;
        }
    }
    return digits[MUSE_PERSON_PIN_DIGITS] == '\0';
}

/* SHA-256(salt || tag || id (LE16) || digits). */
static bool pin_hash(muse_person_sha256_t sha, const uint8_t salt[MUSE_PERSON_SALT_LEN],
                     uint16_t id, const char *digits, uint8_t out[MUSE_PERSON_HASH_LEN])
{
    uint8_t buf[MUSE_PERSON_SALT_LEN + sizeof(MUSE_PERSON_TAG) - 1 + 2 + MUSE_PERSON_PIN_DIGITS];
    size_t n = 0;
    memcpy(buf + n, salt, MUSE_PERSON_SALT_LEN);
    n += MUSE_PERSON_SALT_LEN;
    memcpy(buf + n, MUSE_PERSON_TAG, sizeof(MUSE_PERSON_TAG) - 1);
    n += sizeof(MUSE_PERSON_TAG) - 1;
    buf[n++] = (uint8_t)(id & 0xFF);
    buf[n++] = (uint8_t)(id >> 8);
    memcpy(buf + n, digits, MUSE_PERSON_PIN_DIGITS);
    n += MUSE_PERSON_PIN_DIGITS;
    return sha(buf, n, out);
}

static bool hash_eq(const uint8_t *a, const uint8_t *b, size_t n)
{
    uint8_t diff = 0;
    for (size_t i = 0; i < n; i++) {
        diff |= (uint8_t)(a[i] ^ b[i]);
    }
    return diff == 0;
}

bool muse_person_store_valid(const muse_person_store_t *store)
{
    if (!store || store->format != MUSE_PERSON_FORMAT || store->count > MUSE_PERSON_MAX) {
        return false;
    }
    for (int i = 0; i < store->count; i++) {
        const muse_person_rec_t *r = &store->people[i];
        if (r->id == 0 || r->id > MUSE_PERSON_MAX || r->name[0] == '\0') {
            return false;
        }
        for (int j = i + 1; j < store->count; j++) {
            if (store->people[j].id == r->id) {
                return false;
            }
        }
    }
    return true;
}

void muse_person_init(muse_person_t *p, const muse_person_store_t *store)
{
    memset(p, 0, sizeof(*p));
    if (muse_person_store_valid(store)) {
        p->store = *store;
    } else {
        p->store.format = MUSE_PERSON_FORMAT;
        p->store.timeout_s = 180;
        p->store.guest_timeout_s = 60;
    }
    p->epoch = 1;
    p->roster_rev = 1;
}

bool muse_person_put(muse_person_t *p, uint16_t id, const char *name, uint32_t color,
                     uint8_t symbol, uint8_t age_band, bool parent)
{
    if (id == 0 || id > MUSE_PERSON_MAX || !name || !name[0] ||
        strlen(name) > MUSE_PERSON_NAME_MAX) {
        return false;
    }
    int i = index_of(p, id);
    if (i < 0) {
        if (p->store.count >= MUSE_PERSON_MAX) {
            return false;
        }
        i = p->store.count++;
        memset(&p->store.people[i], 0, sizeof(p->store.people[i]));
    }
    muse_person_rec_t *r = &p->store.people[i];
    r->id = id;
    memset(r->name, 0, sizeof(r->name));
    memcpy(r->name, name, strlen(name));
    r->color = color;
    r->symbol = symbol;
    r->age_band = age_band;
    r->flags |= MUSE_PERSON_FLAG_ENABLED;
    if (parent) {
        r->flags |= MUSE_PERSON_FLAG_PARENT;
    } else {
        r->flags &= (uint8_t)~MUSE_PERSON_FLAG_PARENT;
    }
    p->dirty = true;
    p->roster_rev++;
    return true;
}

bool muse_person_remove(muse_person_t *p, uint16_t id)
{
    int i = index_of(p, id);
    if (i < 0) {
        return false;
    }
    for (int j = i + 1; j < p->store.count; j++) {
        p->store.people[j - 1] = p->store.people[j];
        p->lock_until_ms[j - 1] = p->lock_until_ms[j];
    }
    p->store.count--;
    memset(&p->store.people[p->store.count], 0, sizeof(p->store.people[0]));
    p->lock_until_ms[p->store.count] = 0;
    p->dirty = true;
    p->roster_rev++;
    if (p->current_id == id) {
        muse_person_clear(p);
    }
    return true;
}

uint16_t muse_person_next_id(const muse_person_t *p)
{
    for (uint16_t id = 1; id <= MUSE_PERSON_MAX; id++) {
        if (index_of(p, id) < 0) {
            return id;
        }
    }
    return 0;
}

const muse_person_rec_t *muse_person_find(const muse_person_t *p, uint16_t id)
{
    int i = index_of(p, id);
    return i >= 0 ? &p->store.people[i] : NULL;
}

muse_person_result_t muse_person_select(muse_person_t *p, uint16_t id, int64_t now_ms)
{
    if (!p->store.enabled) {
        return MUSE_PERSON_OFF;
    }
    if (id == MUSE_PERSON_GUEST_ID) {
        if (!p->store.guest_on) {
            return MUSE_PERSON_UNKNOWN;
        }
        start_session(p, id, now_ms);
        return MUSE_PERSON_OK;
    }
    int i = index_of(p, id);
    if (i < 0 || !(p->store.people[i].flags & MUSE_PERSON_FLAG_ENABLED)) {
        return MUSE_PERSON_UNKNOWN;
    }
    if (p->lock_until_ms[i] > now_ms) {
        return MUSE_PERSON_LOCKED;
    }
    if (p->store.people[i].pin_on) {
        return MUSE_PERSON_NEED_PIN;
    }
    start_session(p, id, now_ms);
    return MUSE_PERSON_OK;
}

muse_person_result_t muse_person_check_pin(muse_person_t *p, uint16_t id, const char *digits,
                                           int64_t now_ms, muse_person_sha256_t sha)
{
    if (!p->store.enabled) {
        return MUSE_PERSON_OFF;
    }
    int i = index_of(p, id);
    if (i < 0 || !(p->store.people[i].flags & MUSE_PERSON_FLAG_ENABLED)) {
        return MUSE_PERSON_UNKNOWN;
    }
    muse_person_rec_t *r = &p->store.people[i];
    if (!r->pin_on) {
        return MUSE_PERSON_OK;
    }
    if (p->lock_until_ms[i] > now_ms) {
        return MUSE_PERSON_LOCKED;
    }
    uint8_t got[MUSE_PERSON_HASH_LEN];
    if (!digits_ok(digits) || !pin_hash(sha, r->salt, id, digits, got) ||
        !hash_eq(got, r->hash, MUSE_PERSON_HASH_LEN)) {
        if (r->tries < 0xFF) {
            r->tries++;
        }
        p->dirty = true;
        if (r->tries >= MUSE_PERSON_FREE_TRIES) {
            p->lock_until_ms[i] = now_ms + MUSE_PERSON_LOCK_MS;
            return MUSE_PERSON_LOCKED_NOW;
        }
        return MUSE_PERSON_WRONG_PIN;
    }
    if (r->tries) {
        r->tries = 0;
        p->dirty = true;
    }
    return MUSE_PERSON_OK;
}

muse_person_result_t muse_person_try_pin(muse_person_t *p, uint16_t id, const char *digits,
                                         int64_t now_ms, muse_person_sha256_t sha)
{
    muse_person_result_t r = muse_person_check_pin(p, id, digits, now_ms, sha);
    if (r == MUSE_PERSON_OK) {
        start_session(p, id, now_ms);
    }
    return r;
}

bool muse_person_set_pin(muse_person_t *p, uint16_t id, const char *digits,
                         muse_person_sha256_t sha, muse_person_salt_t salt)
{
    int i = index_of(p, id);
    if (i < 0 || !digits_ok(digits)) {
        return false;
    }
    muse_person_rec_t *r = &p->store.people[i];
    uint8_t new_salt[MUSE_PERSON_SALT_LEN];
    uint8_t new_hash[MUSE_PERSON_HASH_LEN];
    if (!salt(new_salt) || !pin_hash(sha, new_salt, id, digits, new_hash)) {
        return false;
    }
    memcpy(r->salt, new_salt, sizeof(r->salt));
    memcpy(r->hash, new_hash, sizeof(r->hash));
    r->pin_on = 1;
    r->tries = 0;
    p->lock_until_ms[i] = 0;
    p->dirty = true;
    p->roster_rev++;
    return true;
}

void muse_person_clear_pin(muse_person_t *p, uint16_t id)
{
    int i = index_of(p, id);
    if (i < 0) {
        return;
    }
    muse_person_rec_t *r = &p->store.people[i];
    r->pin_on = 0;
    r->tries = 0;
    memset(r->salt, 0, sizeof(r->salt));
    memset(r->hash, 0, sizeof(r->hash));
    p->lock_until_ms[i] = 0;
    p->dirty = true;
    p->roster_rev++;
}

int64_t muse_person_lock_remaining_ms(const muse_person_t *p, uint16_t id, int64_t now_ms)
{
    int i = index_of(p, id);
    if (i < 0 || p->lock_until_ms[i] <= now_ms) {
        return 0;
    }
    return p->lock_until_ms[i] - now_ms;
}

void muse_person_clear(muse_person_t *p)
{
    p->current_id = 0;
    p->epoch++;
    p->selected_ms = 0;
    p->activity_ms = 0;
    p->expires_ms = 0;
}

void muse_person_activity(muse_person_t *p, int64_t now_ms)
{
    if (!p->current_id) {
        return;
    }
    p->activity_ms = now_ms;
    p->expires_ms = now_ms + timeout_ms(p, p->current_id);
}

bool muse_person_tick(muse_person_t *p, int64_t now_ms, bool busy)
{
    if (!p->current_id) {
        return false;
    }
    if (busy) {
        muse_person_activity(p, now_ms);
        return false;
    }
    if (now_ms >= p->expires_ms) {
        muse_person_clear(p);
        return true;
    }
    return false;
}

bool muse_person_talk_allowed(const muse_person_t *p, int64_t now_ms)
{
    if (!p->store.enabled) {
        return true;
    }
    return p->current_id != 0 && now_ms < p->expires_ms;
}

void muse_person_snapshot(const muse_person_t *p, int64_t now_ms, muse_person_snapshot_t *out)
{
    memset(out, 0, sizeof(*out));
    out->enabled = p->store.enabled != 0;
    out->epoch = p->epoch;
    if (!p->current_id || now_ms >= p->expires_ms) {
        return;
    }
    out->person_id = p->current_id;
    out->guest = p->current_id == MUSE_PERSON_GUEST_ID;
    out->selected_ms = p->selected_ms;
    out->expires_ms = p->expires_ms;
    out->remaining_ms = p->expires_ms - now_ms;
    if (out->guest) {
        memcpy(out->name, "訪客", sizeof("訪客"));
        return;
    }
    const muse_person_rec_t *r = muse_person_find(p, p->current_id);
    if (r) {
        memcpy(out->name, r->name, sizeof(out->name));
    }
}

void muse_person_set_enabled(muse_person_t *p, bool on)
{
    p->store.enabled = on ? 1 : 0;
    if (!on) {
        muse_person_clear(p);
    }
    p->dirty = true;
}

void muse_person_set_guest(muse_person_t *p, bool on)
{
    p->store.guest_on = on ? 1 : 0;
    if (!on && p->current_id == MUSE_PERSON_GUEST_ID) {
        muse_person_clear(p);
    }
    p->dirty = true;
}

void muse_person_set_timeout(muse_person_t *p, uint16_t timeout_s)
{
    if (timeout_s < 30) {
        timeout_s = 30;
    }
    if (timeout_s > 3600) {
        timeout_s = 3600;
    }
    p->store.timeout_s = timeout_s;
    p->dirty = true;
}
