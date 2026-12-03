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
 * Drives muse_person_core.c for tests/test_muse_person.py: one command a
 * line on stdin, one answer a line on stdout. SHA-256 is portable/
 * mg_link_setup's builtin backend (the gadget uses PSA's). The "store" is
 * the record the last command left: `reboot` starts again from it, as NVS
 * would. `fresh` seeds three people (1 KidA, 2 KidB, 3 Parent), the
 * picker on, the guest on, timeouts 180 s / 60 s.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mgls_crypto.h"
#include "muse_person_core.h"

static bool sha(const uint8_t *data, size_t len, uint8_t out[32])
{
    return mglsc_sha256(data, len, out) == 0;
}

static int s_salt_seed;
static bool salt(uint8_t out[MUSE_PERSON_SALT_LEN])
{
    for (int i = 0; i < MUSE_PERSON_SALT_LEN; i++) {
        out[i] = (uint8_t)(0x20 + s_salt_seed * 16 + i);
    }
    s_salt_seed++;
    return true;
}

static const char *RESULT[] = {"ok", "needpin", "wrong", "lockednow", "locked", "unknown", "off"};

static void snap(const muse_person_t *p, long long now)
{
    muse_person_snapshot_t s;
    muse_person_snapshot(p, now, &s);
    printf("id=%u name=%s epoch=%u guest=%d left=%lld allowed=%d\n", s.person_id, s.name,
           (unsigned)s.epoch, s.guest, (long long)s.remaining_ms,
           muse_person_talk_allowed(p, now));
}

int main(void)
{
    muse_person_t p;
    muse_person_store_t store;
    bool stored = false;
    muse_person_init(&p, NULL);
    char line[256];
    while (fgets(line, sizeof(line), stdin)) {
        char cmd[32] = "", a[64] = "";
        long long now = 0;
        int n1 = 0, n2 = 0;
        if (sscanf(line, "%31s", cmd) != 1) continue;
        if (!strcmp(cmd, "fresh")) {
            muse_person_init(&p, NULL);
            p.store.enabled = 1;
            p.store.guest_on = 1;
            muse_person_put(&p, 1, "KidA", 0x38BDF8, 0, MUSE_PERSON_AGE_ELEMENTARY, false);
            muse_person_put(&p, 2, "KidB", 0xF472B6, 1, MUSE_PERSON_AGE_ELEMENTARY, false);
            muse_person_put(&p, 3, "Parent", 0xFACC15, 2, MUSE_PERSON_AGE_PARENT, true);
            stored = false;
            snap(&p, 0);
        } else if (!strcmp(cmd, "reboot")) {
            sscanf(line, "%*s %lld", &now);
            muse_person_init(&p, stored ? &store : NULL);
            snap(&p, now);
        } else if (!strcmp(cmd, "select")) {
            sscanf(line, "%*s %d %lld", &n1, &now);
            printf("r=%s ", RESULT[muse_person_select(&p, (uint16_t)n1, now)]);
            snap(&p, now);
        } else if (!strcmp(cmd, "pin")) {
            sscanf(line, "%*s %d %63s %lld", &n1, a, &now);
            printf("r=%s ", RESULT[muse_person_try_pin(&p, (uint16_t)n1, a, now, sha)]);
            snap(&p, now);
        } else if (!strcmp(cmd, "check")) {
            sscanf(line, "%*s %d %63s %lld", &n1, a, &now);
            printf("r=%s ", RESULT[muse_person_check_pin(&p, (uint16_t)n1, a, now, sha)]);
            snap(&p, now);
        } else if (!strcmp(cmd, "setpin")) {
            sscanf(line, "%*s %d %63s", &n1, a);
            printf("set=%d\n", muse_person_set_pin(&p, (uint16_t)n1, a, sha, salt));
        } else if (!strcmp(cmd, "clearpin")) {
            sscanf(line, "%*s %d", &n1);
            muse_person_clear_pin(&p, (uint16_t)n1);
            printf("ok\n");
        } else if (!strcmp(cmd, "clear")) {
            muse_person_clear(&p);
            snap(&p, now);
        } else if (!strcmp(cmd, "tick")) {
            sscanf(line, "%*s %lld %d", &now, &n2);
            printf("expired=%d ", muse_person_tick(&p, now, n2 != 0));
            snap(&p, now);
        } else if (!strcmp(cmd, "activity")) {
            sscanf(line, "%*s %lld", &now);
            muse_person_activity(&p, now);
            snap(&p, now);
        } else if (!strcmp(cmd, "snap")) {
            sscanf(line, "%*s %lld", &now);
            snap(&p, now);
        } else if (!strcmp(cmd, "enable")) {
            sscanf(line, "%*s %d", &n1);
            muse_person_set_enabled(&p, n1 != 0);
            snap(&p, now);
        } else if (!strcmp(cmd, "guest")) {
            sscanf(line, "%*s %d", &n1);
            muse_person_set_guest(&p, n1 != 0);
            snap(&p, now);
        } else if (!strcmp(cmd, "timeout")) {
            sscanf(line, "%*s %d", &n1);
            muse_person_set_timeout(&p, (uint16_t)n1);
            printf("ok\n");
        } else if (!strcmp(cmd, "put")) {
            sscanf(line, "%*s %d %63s", &n1, a);
            printf("put=%d\n", muse_person_put(&p, (uint16_t)n1, a, 0x123456, 0, 2, false));
        } else if (!strcmp(cmd, "remove")) {
            sscanf(line, "%*s %d %lld", &n1, &now);
            printf("remove=%d ", muse_person_remove(&p, (uint16_t)n1));
            snap(&p, now);
        } else if (!strcmp(cmd, "nextid")) {
            printf("next=%u\n", muse_person_next_id(&p));
        } else if (!strcmp(cmd, "rename")) {
            sscanf(line, "%*s %d %63s", &n1, a);
            const muse_person_rec_t *r = muse_person_find(&p, (uint16_t)n1);
            bool ok = r && muse_person_put(&p, (uint16_t)n1, a, r->color, r->symbol,
                                           r->age_band, (r->flags & MUSE_PERSON_FLAG_PARENT) != 0);
            printf("rename=%d\n", ok);
        } else if (!strcmp(cmd, "rev")) {
            printf("rev=%u count=%u\n", (unsigned)p.roster_rev, p.store.count);
        } else if (!strcmp(cmd, "lockleft")) {
            sscanf(line, "%*s %d %lld", &n1, &now);
            printf("lock=%lld\n", (long long)muse_person_lock_remaining_ms(&p, (uint16_t)n1, now));
        } else if (!strcmp(cmd, "dump")) {
            const uint8_t *b = (const uint8_t *)&p.store;
            for (size_t i = 0; i < sizeof(p.store); i++) {
                printf("%02x", b[i]);
            }
            printf("\n");
        } else {
            printf("?\n");
        }
        if (p.dirty) {
            store = p.store;
            stored = true;
            p.dirty = false;
        }
        fflush(stdout);
    }
    return 0;
}
