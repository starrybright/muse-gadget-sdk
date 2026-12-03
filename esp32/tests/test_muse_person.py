# Copyright (c) Meta Platforms, Inc. and affiliates.
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#     http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.

"""The person picker's rules.

muse_person_core.c is pure C, run here through tests/muse_person_harness.c
with portable/mg_link_setup's builtin SHA-256: sessions and their epochs,
idle expiry (never while busy), the guest's shorter session, PINs (salted
SHA-256, never the digits; three wrong lock for 30 s), and what survives a
reboot. The security wiring (the voice gate, the held-note person check,
profile.* never carrying PIN material) is checked in the sources below.
"""

from __future__ import annotations

import hashlib
import os
import re
import shlex
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
REPO = ROOT.parent
MUSE = ROOT / "components" / "muse"
PORTABLE = REPO / "portable" / "mg_link_setup"

SEC = 1000


def build(tmp):
    exe = Path(tmp) / "person"
    cc = shlex.split(os.environ.get("CC", "cc"))
    subprocess.run(cc + ["-std=c11", "-Wall", "-Wextra", "-Werror", "-I", str(MUSE),
                         "-I", str(PORTABLE / "include"), "-I", str(PORTABLE / "src" / "crypto"),
                         str(ROOT / "tests" / "muse_person_harness.c"), str(MUSE / "muse_person_core.c"),
                         str(PORTABLE / "src" / "crypto" / "mgls_crypto_builtin.c"),
                         str(PORTABLE / "src" / "crypto" / "mgls_uecc.c"), "-lm", "-o", str(exe)],
                   check=True, capture_output=True, text=True)
    return exe


class Harness:
    def __init__(self, exe):
        self.p = subprocess.Popen([str(exe)], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)

    def __call__(self, line):
        self.p.stdin.write(line + "\n")
        self.p.stdin.flush()
        return self.p.stdout.readline().strip()

    def close(self):
        self.p.stdin.close()
        self.p.wait(timeout=10)


class PersonTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        cls.exe = build(cls.tmp.name)

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def setUp(self):
        self.h = Harness(self.exe)
        self.h("fresh")

    def tearDown(self):
        self.h.close()

    def test_nobody_selected_cannot_talk(self):
        out = self.h("snap 0")
        self.assertIn("id=0", out)
        self.assertIn("allowed=0", out)

    def test_select_starts_a_session_and_moves_the_epoch(self):
        out = self.h("select 1 1000")
        self.assertIn("r=ok", out)
        self.assertIn("id=1", out)
        self.assertIn("name=KidA", out)
        self.assertIn("allowed=1", out)
        epoch = int(re.search(r"epoch=(\d+)", out).group(1))
        out = self.h("select 2 2000")
        self.assertIn("id=2", out)
        self.assertGreater(int(re.search(r"epoch=(\d+)", out).group(1)), epoch)

    def test_session_expires_after_the_idle_timeout(self):
        self.h("select 1 0")
        self.assertIn("expired=0", self.h(f"tick {179 * SEC} 0"))
        out = self.h(f"tick {180 * SEC} 0")
        self.assertIn("expired=1", out)
        self.assertIn("id=0", out)
        self.assertIn("allowed=0", out)

    def test_busy_never_expires_and_activity_restarts_the_clock(self):
        self.h("select 1 0")
        self.assertIn("expired=0", self.h(f"tick {600 * SEC} 1"))
        self.h(f"activity {600 * SEC}")
        self.assertIn("expired=0", self.h(f"tick {779 * SEC} 0"))
        self.assertIn("expired=1", self.h(f"tick {780 * SEC} 0"))

    def test_clear_ends_the_session(self):
        self.h("select 1 0")
        out = self.h("clear")
        self.assertIn("id=0", out)
        self.assertIn("allowed=0", out)

    def test_guest_gets_the_shorter_session(self):
        out = self.h("select 65535 0")
        self.assertIn("r=ok", out)
        self.assertIn("guest=1", out)
        self.assertIn("expired=1", self.h(f"tick {60 * SEC} 0"))

    def test_guest_off_is_unknown(self):
        self.h("guest 0")
        self.assertIn("r=unknown", self.h("select 65535 0"))

    def test_unknown_person_is_refused(self):
        self.assertIn("r=unknown", self.h("select 7 0"))

    def test_pin_flow(self):
        self.assertIn("set=1", self.h("setpin 2 1234"))
        self.assertIn("r=needpin", self.h("select 2 0"))
        self.assertIn("r=wrong", self.h("pin 2 0000 0"))
        self.assertIn("r=wrong", self.h("pin 2 0000 0"))
        self.assertIn("r=lockednow", self.h("pin 2 0000 0"))
        self.assertIn("r=locked", self.h("pin 2 1234 1000"))  # right, but locked
        self.assertIn("lock=29000", self.h("lockleft 2 1000"))
        out = self.h(f"pin 2 1234 {31 * SEC}")
        self.assertIn("r=ok", out)
        self.assertIn("id=2", out)

    def test_check_pin_starts_no_session(self):
        self.h("setpin 2 1234")
        out = self.h("check 2 1234 0")
        self.assertIn("r=ok", out)
        self.assertIn("id=0", out)

    def test_pin_record_is_salted_sha256_never_the_digits(self):
        self.h("setpin 2 1234")
        blob = bytes.fromhex(self.h("dump"))
        self.assertNotIn(b"1234", blob)
        # Person 2's record: find its salt by recomputing every candidate
        # hash window is overkill; the salt is the harness's first salt.
        salt = bytes(0x20 + i for i in range(16))
        want = hashlib.sha256(salt + b"mg-person-v1" + (2).to_bytes(2, "little") + b"1234").digest()
        self.assertIn(want, blob)
        self.assertIn(salt, blob)

    def test_reboot_keeps_people_and_pins_but_no_session(self):
        self.h("setpin 2 1234")
        self.h("select 1 0")
        out = self.h("reboot 5000")
        self.assertIn("id=0", out)
        self.assertIn("r=needpin", self.h("select 2 6000"))
        self.assertIn("r=ok", self.h("pin 2 1234 6000"))

    def test_picker_off_lets_everyone_talk(self):
        self.h("enable 0")
        out = self.h("snap 0")
        self.assertIn("allowed=1", out)
        self.assertIn("r=off", self.h("select 1 0"))

    def test_put_rejects_bad_ids_and_long_names(self):
        self.assertIn("put=0", self.h("put 9 Nope"))
        self.assertIn("put=0", self.h("put 4 " + "x" * 25))
        self.assertIn("put=1", self.h("put 4 KidC"))

    def test_remove_current_person_ends_the_session(self):
        out = self.h("select 1 0")
        epoch = int(re.search(r"epoch=(\d+)", out).group(1))
        out = self.h("remove 1 1000")
        self.assertIn("remove=1", out)
        self.assertIn("id=0", out)
        self.assertIn("allowed=0", out)
        self.assertGreater(int(re.search(r"epoch=(\d+)", out).group(1)), epoch)
        self.assertIn("r=unknown", self.h("select 1 2000"))

    def test_remove_other_person_keeps_the_session(self):
        self.h("select 1 0")
        out = self.h("remove 2 1000")
        self.assertIn("remove=1", out)
        self.assertIn("id=1", out)
        self.assertIn("allowed=1", out)

    def test_remove_survives_reboot_and_unknown_remove_fails(self):
        self.h("remove 2 0")
        self.h("reboot 1000")
        self.assertIn("r=unknown", self.h("select 2 2000"))
        self.assertIn("r=ok", self.h("select 1 2000"))
        self.assertIn("remove=0", self.h("remove 7 3000"))

    def test_next_id_reuses_the_smallest_gap(self):
        self.assertIn("next=4", self.h("nextid"))
        self.h("remove 2 0")
        self.assertIn("next=2", self.h("nextid"))
        self.h("put 2 KidB2")
        self.assertIn("next=4", self.h("nextid"))

    def test_next_id_full_roster(self):
        for i in range(4, 9):
            self.assertIn("put=1", self.h(f"put {i} Kid{i}"))
        self.assertIn("next=0", self.h("nextid"))  # full: add (next_id + put) has nowhere to go
        self.assertIn("put=1", self.h("put 8 Again"))  # replacing an existing id still works
        self.assertIn("count=8", self.h("rev"))

    def test_rename_keeps_the_pin(self):
        self.h("setpin 2 1234")
        self.assertIn("rename=1", self.h("rename 2 KidBee"))
        self.assertIn("r=needpin", self.h("select 2 0"))
        out = self.h("pin 2 1234 0")
        self.assertIn("r=ok", out)
        self.assertIn("name=KidBee", out)

    def test_rename_rejects_empty_and_long_names(self):
        self.assertIn("rename=0", self.h("rename 2 " + "x" * 25))
        self.assertIn("rename=0", self.h("rename 7 Nobody"))
        out = self.h("select 2 0")
        self.assertIn("name=KidB", out)  # untouched

    def test_roster_rev_moves_on_roster_changes(self):
        rev = int(re.search(r"rev=(\d+)", self.h("rev")).group(1))
        self.h("put 4 KidC")
        rev2 = int(re.search(r"rev=(\d+)", self.h("rev")).group(1))
        self.assertGreater(rev2, rev)
        self.h("setpin 4 1234")
        rev3 = int(re.search(r"rev=(\d+)", self.h("rev")).group(1))
        self.assertGreater(rev3, rev2)
        self.h("clearpin 4")
        rev4 = int(re.search(r"rev=(\d+)", self.h("rev")).group(1))
        self.assertGreater(rev4, rev3)
        self.h("remove 4 0")
        rev5 = int(re.search(r"rev=(\d+)", self.h("rev")).group(1))
        self.assertGreater(rev5, rev4)
        self.h("select 1 0")  # a session change is not a roster change
        self.assertEqual(rev5, int(re.search(r"rev=(\d+)", self.h("rev")).group(1)))

    def test_timeout_setting_clamps(self):
        self.h("timeout 5")
        self.h("select 1 0")
        self.assertIn("expired=0", self.h(f"tick {29 * SEC} 0"))
        self.assertIn("expired=1", self.h(f"tick {30 * SEC} 0"))


class WiringTest(unittest.TestCase):
    """The rules above only matter if the gadget enforces them."""

    def test_voice_gate_refuses_a_press_outside_a_session(self):
        voice = (MUSE / "muse_voice.c").read_text()
        self.assertIn("muse_person_may_talk()", voice)
        self.assertIn("muse_person_request_picker()", voice)
        self.assertIn("held_person_ok", voice)

    def test_profile_commands_carry_no_pin_material(self):
        person = (MUSE / "muse_person.c").read_text()
        self.assertIn('"profile.get"', person)
        self.assertIn('"profile.list"', person)
        self.assertIn('"profile.clear"', person)
        for banned in ("pin_hash", "->hash", "->salt", '"hash"', '"salt"'):
            self.assertNotIn(banned, person)

    def test_rename_command_is_wired_without_pin_material(self):
        person = (MUSE / "muse_person.c").read_text()
        self.assertIn('"profile.rename"', person)
        noise = (ROOT / "main" / "noise_control.cpp").read_text()
        self.assertIn('"profile.rename"', noise)

    def test_picker_yields_to_the_passcode_lock(self):
        ui = (MUSE / "muse_person_ui.c").read_text()
        self.assertIn("muse_passcode_ui_locked_face()", ui)

    def test_overlays_are_translucent_over_the_face(self):
        ui = (MUSE / "muse_person_ui.c").read_text()
        self.assertIn("LV_OPA_60", ui)
        self.assertIn("spawn_stars", ui)
        self.assertIn("ring_update", ui)

    def test_picker_pages_with_the_tileview(self):
        # The picker lives on the face tile and lets horizontal swipes
        # bubble to the tileview, so Settings/Status stay reachable
        # exactly as from the bare face (no gear button anywhere).
        ui = (MUSE / "muse_person_ui.c").read_text()
        self.assertIn("LV_OBJ_FLAG_GESTURE_BUBBLE", ui)
        self.assertIn("LV_OBJ_FLAG_SCROLL_CHAIN_HOR", ui)
        main_ui = (MUSE / "muse_ui.c").read_text()
        self.assertIn("muse_person_ui_build(s_face,", main_ui)

    def test_chip_shifts_the_top_rows_and_the_clock_yields(self):
        main_ui = (MUSE / "muse_ui.c").read_text()
        self.assertIn("muse_person_ui_chip_visible()", main_ui)
        self.assertIn("MUSE_PERSON_CHIP_H + 6", main_ui)
        self.assertIn("muse_home_set_clock_visible(!muse_person_ui_covering())", main_ui)

    def test_commands_are_advertised_with_routing_guidance(self):
        noise = (ROOT / "main" / "noise_control.cpp").read_text()
        self.assertIn('"profile.get"', noise)
        self.assertIn("epoch", noise)


if __name__ == "__main__":
    unittest.main()
