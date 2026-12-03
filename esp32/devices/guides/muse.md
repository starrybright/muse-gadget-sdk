<!--
Copyright (c) Meta Platforms, Inc. and affiliates.

Licensed under the Apache License, Version 2.0 (the "License");
you may not use this file except in compliance with the License.
You may obtain a copy of the License at

    http://www.apache.org/licenses/LICENSE-2.0

Unless required by applicable law or agreed to in writing, software
distributed under the License is distributed on an "AS IS" BASIS,
WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
See the License for the specific language governing permissions and
limitations under the License.
-->
# Muse Gadget with a screen

An ESP32 board running the Muse Gadget SDK firmware with its own screen: it
shows Muse's avatar, and on boards with a microphone people talk to Muse
from it. Muse uses it through the commands it lists.

## What it can do

- On boards with a microphone, people talk to Muse from it: holding the talk
  button (or the on-screen microphone on touch-only boards) records a voice
  note, sent on release. Toggle-recording boards start and send with
  successive presses. Replies show on the screen.
- If it lists `display.*` commands, Muse can show images on its screen. An
  image replaces the usual screen until `display.show_animation` or a device
  press.
- If it lists `camera.capture`, it has a camera Muse can take a still photo
  with when the user asks.
- If it lists `sensors.read`, it reports the room's air readings.
- If it lists `device.discover`, it's a bridge to the home network. Its scan
  takes up to about 90 seconds: work from the last result. Muse reaches
  found devices through its network tunnel.
- If it lists `ble.*` commands, it can scan for and talk to nearby Bluetooth
  LE devices: one at a time, and only devices the user means.
- `device.health` reports battery and charging on boards with a battery.

## Controls

- The talk button (or on-screen microphone), and the settings menu.

## Shared gadgets

- If it lists `profile.get`, people share this gadget: call it each voice
  turn and answer as that person, in their own side chat. A new `epoch`
  means a new person; `person_id` 0 means nobody is picked. `profile.clear`
  ends the session. People and PINs are set in Settings > People; PINs only
  prevent mix-ups, so keep topics kid-safe.

## Recovery

- Settings > Reset pairing forgets Wi-Fi and the pairing.
- If it's frozen, turn it off and on again.

## Limits

- It does only what its commands offer.
- Commands work only while it's connected.
