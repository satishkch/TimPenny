# Checking a new build

A checklist for boards you've just flashed, in the order that finds problems
fastest. Each step assumes the ones before it pass. Setup and flashing are
in the [README](../README.md#setup); commands are in [commands.md](commands.md).

## 1. Stick alone (USB, no Hub)

Open the monitor: `idf.py -p <port> monitor` in `stick/` (exit with `Ctrl-]`).

- [ ] The boot log shows, in order: `board: power latched`, `qmi8658: found
      QMI8658`, `6-DOF on: ±16 g, ±2048 dps, ODR 896.8 Hz`, then the
      `Type 'help'` banner.
- [ ] `stats` twice, a few seconds apart: `samples` rises by about 883 a
      second; `gaps`, `ts glitches` and `i2c errors` stay at 0 (a few gaps
      at boot are fine).
- [ ] The screen shows the power-on picker, then **"Hold still"**, then the
      play screen once the stick lies still for a second.
- [ ] With a battery fitted, unplug USB: the stick stays on. Hold PWR 2 s:
      it switches off.

## 2. Hub alone

- [ ] The computer sees a MIDI device called **TimPenny**
      (`python3 tools/midi_monitor.py --list`).
- [ ] `python3 tools/hub_cmd.py stats` answers and shows USB mounted.
- [ ] `hub_cmd.py "test on"` with `midi_monitor.py` running: Program Change
      47, then a note every second alternating G2 and C3. `test off` to stop.
- [ ] `python3 tools/hub_cmd.py --flash` reflashes without the BOOT button.

## 3. Link

- [ ] Switch a stick on near the Hub: its card turns green within a second
      and the stick says **Hub linked**.
- [ ] `stick_cmd.py hit` plays a note; Hub `link` shows the stick with 0
      missing and a latency of a few ms.
- [ ] Optional loss test: Hub `linkreset`, stick `hb 20` (50 packets a
      second) for a minute, then Hub `link`: missing should be well under
      1%. Put it back with `hb 500`.
- [ ] Reset the stick while linked: it relinks, and restarts don't count as
      loss.

## 4. Playing

Start the synth ([host-audio-mac.md](host-audio-mac.md) or
[host-audio-pi.md](host-audio-pi.md)).

- [ ] Choose the hand on each stick's power-on picker. With both on, the Hub
      shows Tim on the left card and Penny on the right (orange if both say
      the same hand).
- [ ] Point at the middle of the drums and hold BOOT 1 s: "straight ahead
      set".
- [ ] Strokes on the pad: one note per stroke, the screen flashes, softer
      strokes give lower velocity on the stick's badge.
- [ ] Left of straight ahead plays the left drum, right plays the right.
- [ ] A fast roll: no doubles, no misses.
- [ ] A twist flick after a hit stops the note; the stick shows "damp".
- [ ] Picking up and putting down the stick doesn't play.
- [ ] On the Hub, tap the drum set, choose 3 drums: both sticks follow
      within a moment.

## 5. Settings and power

- [ ] Change the mode and sensitivity in setup (lay flat, hold the screen
      2 s), power off and on: kept.
- [ ] Change a drum's note on the Hub, power it off (hold PWR 3 s, let go)
      and on: kept.
- [ ] On battery, the stick's % is plausible on both its screen and the
      Hub's card.

## 6. Optional measurements

- [ ] `stick_cmd.py screen test 15` then `stats`: no new IMU gaps while the
      screen redraws nonstop.
- [ ] `dettime` after playing: the slowest detector step stays well under
      1.1 ms (about 130 µs is normal).
- [ ] The [latency test](commands.md#latency-test) on your speaker.
