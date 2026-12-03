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
 * The person picker's rules, pure C with no IDF and no LVGL so the host
 * tests run them (tests/test_muse_person.py):
 *
 *   - who may use a shared gadget: up to MUSE_PERSON_MAX people, each with
 *     a name, a colour and a symbol (the picker shows all three, so a child
 *     who can't read yet can still find their tile), plus an optional
 *     4-digit PIN (salted SHA-256, never the digits);
 *   - the session: selecting a person starts one with a fresh epoch;
 *     clearing, switching and expiring move the epoch on, so a voice turn
 *     can be tied to (person_id, epoch) and a stale epoch never passes;
 *   - expiry: a session ends after its idle timeout (the guest's is
 *     shorter), never while busy (a turn in flight); a reboot starts with
 *     nobody selected;
 *   - wrong PINs: MUSE_PERSON_FREE_TRIES in a row lock that person for
 *     MUSE_PERSON_LOCK_MS; the count is stored, the lock itself is not
 *     (a reboot ends the wait but not the count).
 *
 * The caller gives the clock (ms), the SHA-256 and the salt source; it
 * stores the record whenever `dirty` is set. Person id 0 is nobody;
 * MUSE_PERSON_GUEST_ID is the guest, who is never stored.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MUSE_PERSON_MAX 8
#define MUSE_PERSON_NAME_MAX 24 /* UTF-8 bytes */
#define MUSE_PERSON_GUEST_ID 0xFFFFu
#define MUSE_PERSON_PIN_DIGITS 4
#define MUSE_PERSON_SALT_LEN 16
#define MUSE_PERSON_HASH_LEN 32
#define MUSE_PERSON_FREE_TRIES 3
#define MUSE_PERSON_LOCK_MS (30 * 1000)
#define MUSE_PERSON_FORMAT 1
#define MUSE_PERSON_TAG "mg-person-v1" /* hashed between the salt and the digits */

#define MUSE_PERSON_FLAG_ENABLED 0x01
#define MUSE_PERSON_FLAG_PARENT 0x02

typedef enum {
    MUSE_PERSON_AGE_PARENT = 0,
    MUSE_PERSON_AGE_PRESCHOOL = 1,
    MUSE_PERSON_AGE_ELEMENTARY = 2,
    MUSE_PERSON_AGE_TEEN = 3,
} muse_person_age_t;

typedef enum {
    MUSE_PERSON_SYM_CIRCLE = 0,
    MUSE_PERSON_SYM_TRIANGLE = 1,
    MUSE_PERSON_SYM_SQUARE = 2,
    MUSE_PERSON_SYM_STAR = 3,
} muse_person_symbol_t;

/* One stored person. Never sent, printed or logged whole: the PIN record
 * (salt, hash) stays on the gadget. */
typedef struct {
    uint16_t id; /* 1..MUSE_PERSON_MAX */
    char name[MUSE_PERSON_NAME_MAX + 1];
    uint32_t color; /* RGB888 */
    uint8_t symbol; /* muse_person_symbol_t */
    uint8_t age_band; /* muse_person_age_t */
    uint8_t flags; /* MUSE_PERSON_FLAG_* */
    uint8_t pin_on;
    uint8_t tries; /* wrong PINs in a row (saturates) */
    uint8_t salt[MUSE_PERSON_SALT_LEN];
    uint8_t hash[MUSE_PERSON_HASH_LEN];
    uint8_t reserved[3];
} muse_person_rec_t;

/* The stored record (the settings store's "persons" blob). */
typedef struct {
    uint8_t format; /* MUSE_PERSON_FORMAT */
    uint8_t enabled; /* the picker is on */
    uint8_t guest_on;
    uint8_t count; /* people in use, 0..MUSE_PERSON_MAX */
    uint16_t timeout_s; /* idle session length */
    uint16_t guest_timeout_s;
    muse_person_rec_t people[MUSE_PERSON_MAX];
} muse_person_store_t;

typedef bool (*muse_person_sha256_t)(const uint8_t *data, size_t len, uint8_t out[32]);
typedef bool (*muse_person_salt_t)(uint8_t salt[MUSE_PERSON_SALT_LEN]);

typedef struct {
    muse_person_store_t store;
    uint16_t current_id; /* 0: nobody selected */
    uint32_t epoch; /* moves on every select, clear and expiry */
    int64_t selected_ms;
    int64_t activity_ms;
    int64_t expires_ms;
    int64_t lock_until_ms[MUSE_PERSON_MAX]; /* per person index; RAM only */
    uint32_t roster_rev; /* RAM only: bumps on every roster change (put,
                            remove, PIN set/clear) so screens rebuild */
    bool dirty; /* store changed: save it */
} muse_person_t;

typedef enum {
    MUSE_PERSON_OK, /* selected (or PIN right): the session is theirs */
    MUSE_PERSON_NEED_PIN, /* the person has a PIN: ask for it */
    MUSE_PERSON_WRONG_PIN, /* wrong, still free tries */
    MUSE_PERSON_LOCKED_NOW, /* wrong, and the lock starts */
    MUSE_PERSON_LOCKED, /* refused unchecked: the lock is running */
    MUSE_PERSON_UNKNOWN, /* no such person (or disabled) */
    MUSE_PERSON_OFF, /* the picker is off: everyone may talk */
} muse_person_result_t;

/* What profile.get reports. */
typedef struct {
    bool enabled;
    uint16_t person_id; /* 0: nobody */
    char name[MUSE_PERSON_NAME_MAX + 1];
    uint32_t epoch;
    bool guest;
    int64_t selected_ms;
    int64_t expires_ms;
    int64_t remaining_ms; /* 0 when nobody */
} muse_person_snapshot_t;

/* store: as loaded (NULL or another format: the defaults, nobody stored,
 * the picker off until the glue seeds it). A session never survives init. */
void muse_person_init(muse_person_t *p, const muse_person_store_t *store);
bool muse_person_store_valid(const muse_person_store_t *store);

/* Adds or replaces a person by id (1..MUSE_PERSON_MAX); keeps any PIN the
 * id already has. False if the id or the name doesn't fit. */
bool muse_person_put(muse_person_t *p, uint16_t id, const char *name, uint32_t color,
                     uint8_t symbol, uint8_t age_band, bool parent);
const muse_person_rec_t *muse_person_find(const muse_person_t *p, uint16_t id);
/* Removes a person; removing the session's person ends the session (the
 * epoch moves on). False if there is no such person. */
bool muse_person_remove(muse_person_t *p, uint16_t id);
/* The smallest unused id in 1..MUSE_PERSON_MAX, or 0 when full. */
uint16_t muse_person_next_id(const muse_person_t *p);

/* Selects a person (or the guest). A person with a PIN answers NEED_PIN
 * and nothing is selected yet; muse_person_try_pin finishes it. */
muse_person_result_t muse_person_select(muse_person_t *p, uint16_t id, int64_t now_ms);
/* digits: MUSE_PERSON_PIN_DIGITS ASCII digits. */
muse_person_result_t muse_person_try_pin(muse_person_t *p, uint16_t id, const char *digits,
                                         int64_t now_ms, muse_person_sha256_t sha);
/* Like try_pin, but a right code starts no session (Settings asks for the
 * current PIN before changing it). Tries and the lock still count. */
muse_person_result_t muse_person_check_pin(muse_person_t *p, uint16_t id, const char *digits,
                                           int64_t now_ms, muse_person_sha256_t sha);
/* Sets (or replaces) a PIN; the caller has already checked the old one
 * where that matters. False if the hash or the salt failed. */
bool muse_person_set_pin(muse_person_t *p, uint16_t id, const char *digits,
                         muse_person_sha256_t sha, muse_person_salt_t salt);
void muse_person_clear_pin(muse_person_t *p, uint16_t id);
/* How long this person's PIN lock still runs (0: not locked). */
int64_t muse_person_lock_remaining_ms(const muse_person_t *p, uint16_t id, int64_t now_ms);

/* Ends the session (switch, clear, screen off past the timeout): the epoch
 * moves on even when nobody was selected. */
void muse_person_clear(muse_person_t *p);
/* A turn started or ended: the idle clock restarts. */
void muse_person_activity(muse_person_t *p, int64_t now_ms);
/* Every frame or so. busy: a turn is in flight (no expiry). True if this
 * expired the session. */
bool muse_person_tick(muse_person_t *p, int64_t now_ms, bool busy);

/* May a press start a turn? With the picker off, always. With it on, only
 * inside a live session. */
bool muse_person_talk_allowed(const muse_person_t *p, int64_t now_ms);
void muse_person_snapshot(const muse_person_t *p, int64_t now_ms, muse_person_snapshot_t *out);

void muse_person_set_enabled(muse_person_t *p, bool on);
void muse_person_set_guest(muse_person_t *p, bool on);
void muse_person_set_timeout(muse_person_t *p, uint16_t timeout_s);

#ifdef __cplusplus
}
#endif
