# How it works

What happens between a stroke and the sound, and why each part is built
the way it is. For the commands mentioned here see [commands.md](commands.md);
for changing the detector see [tuning.md](tuning.md).

- [The radio link](#the-radio-link)
- [The stick's IMU](#the-sticks-imu)
- [The hit detector](#the-hit-detector)
- [Damp](#damp)
- [The stick's screen and touch](#the-sticks-screen-and-touch)
- [The Hub](#the-hub)
- [Battery](#battery)
- [What is saved](#what-is-saved)

## The radio link

- The Hub broadcasts a **beacon** 5 times a second on Wi-Fi channel 11
  (`TP_WIFI_CHANNEL` in `common/include/tp_proto.h`). There is no access
  point; ESP-NOW only.
- A stick learns the Hub's MAC address from the beacon, then sends
  **unicast**, which gets radio-level ACKs and retries. If a HIT or DAMP
  still fails, the stick resends it (up to 3 tries) with the same sequence
  number, and the Hub drops the copies.
- A stick that restarts begins its sequence numbers at 0 again. The Hub
  tells a restart from a resend by the stick's clock: a resend repeats the
  timestamp, a restart makes it jump back.
- **Heartbeats** every 500 ms carry the stick's battery and clock-sync data.
  The Hub works out each stick's clock offset NTP-style, keeping the
  lowest-delay exchange of the last 8. That lets it report how long ago, on
  its own clock, each hit happened.
- The beacon also carries the **drum set** (count and notes), so a change
  on the Hub reaches both sticks within 0.2 s.
- The Hub tells the sticks apart by radio address, not by hand. Two sticks
  set to the same hand both still play; the Hub flags it in orange.

**Latency** on the Hub's `link` is the stick's event time (the IMU sample
of the hit) to the Note On written to USB: the stick's queue, the radio and
the Hub. It leaves out USB delivery (≤ 1 ms) and the synth. The offset
assumes equal delay each way, so the absolute figure can be off by up to
half the sync round trip (about ±1.5 ms); jitter and differences between
hits are exact.

**Why channel 11:** a 150-hit test on channels 1, 6 and 11 in a room with a
busy 40 MHz Wi-Fi network on channel 8 gave 15, 39 and 0 sends slower than
4 ms. Your room may differ; see
[troubleshooting](troubleshooting.md#notes-arrive-late-or-get-lost).

## The stick's IMU

- QMI8658 at its 896.8 Hz setting (the real rate is about 882.8 Hz; the
  IMU's clock runs ~1.6% slow), accel ±16 g, gyro ±2048 °/s.
- The IMU's interrupt pins only reach the S3 through the I/O expander, so
  the firmware **polls** on a 300 µs hardware timer instead: read STATUS,
  then the 12 data bytes. The IMU's own sample counter (`imu_ts`) shows any
  missed sample as a gap.
- The IMU runs in **locking mode** (datasheet §13). Without it, about 1 read
  in 2,000 mixed two samples.
- The IMU task is the highest priority and runs alone on core 1; Wi-Fi and
  the screen run on core 0. Its interrupts are installed from core 1.
- Flash runs in **QIO** mode with a 32 KB instruction cache. With DIO and
  16 KB, screen drawing on core 0 starved the IMU through the shared flash
  cache and lost a quarter of the samples.

`stats` on the stick shows samples, gaps and the slowest read.

## The hit detector

`common/tp_hitdet.c` runs on every IMU sample. `tools/replay.py` compiles the
same file on the computer, so settings tuned on a capture behave the same on
the stick.

- **Calibration.** Whenever the stick lies still for 1 s it re-measures the
  gyro bias and which way is up. Hits are off until the first still second,
  so the stick shows **"Hold still"** after power-on.
- **Orientation.** The stick keeps its 3-D orientation (a quaternion) from
  the gyro, with the tilt corrected by the accelerometer when it sees only
  gravity. From that: pitch (tip above or below horizontal), roll (twist
  about the stick) and yaw (where the tip points left or right).
- **Timing.** Per sample the detector does only plain arithmetic, from
  internal RAM. Angles are worked out only when a hit fires. The slowest
  step is about 130 µs of the 1.1 ms between samples (`dettime`).
- The note goes to the Hub first; logging comes after.

### Pad mode (the default)

- **Hit** = | |a| − 1 g | over `impact_mg` (3 g), after a swing of at least
  `min_swing_dps` within the last `swing_window_ms`. One hit per impact, then
  nothing for `refractory_ms` (70 ms, which still allows ~14 strokes/s per
  stick).
- **Swing speed** is rotation *across* the stick. Twisting about its own
  length doesn't count; that's what most bumps are.
- An optional sharp-change gate (`jerk_mg`) is off: a pillow slows the stick
  over ~30 ms, with no spike.

### Air mode

No pad: the hit fires when a downward swing of the tip slows to
`air_stop_pct` (50%) of its fastest, which is the wrist braking at the
bottom of the stroke. The swing must pass `air_swing_dps` (400 °/s) to
count: strokes in testing peaked at 478 °/s or faster, while holding,
raising and waving stayed at 298 °/s or less.

"Downward" needs to know which end is the tip. The stick learns that while
you play: during a swing the centrifugal pull along the stick points away
from the wrist. `det` shows what it learned ("tip end ..."). Only the very
first stroke after power-on can be missed while it learns.

### Velocity

The fastest swing in the 100 ms before the hit, mapped from `vel_min_dps`
(300 °/s) to `vel_max_dps` (1500 °/s) onto `vel_floor` (10) to 127, shaped
by `vel_curve_pct` (100 = linear). Swing speed is used because a hard hit
can clip the accelerometer at 16 g; the gyro doesn't clip.

### Which drum

The drum is picked by **yaw**, the stick's left/right angle, taken
`angle_lag_ms` before the impact. Roll and pitch were tried and didn't
separate the drums; yaw did cleanly.

- Yaw 0 is **straight ahead**. It's set the first time the stick lies still
  after power-on, and again whenever you hold BOOT for 1 s (or type `home`).
- The drums are split around straight ahead:

  | Drums | Ranges |
  |---|---|
  | 2 | left of 0° / right of 0° |
  | 3 | left of −27° / middle / right of +28° |
  | 4 | split at −40°, 0°, +40° (outer drums ~120° apart) |

- The boards have no magnetometer, so yaw drifts a few degrees a minute.
  Each hit nudges the centre (`yaw_track_pct`) so that drum's hits sit
  `yaw_gap_deg`/2 from the boundary, which follows slow drift.
- Yaw is read from where the tip actually points, so a stroke (which swings
  and twists at once) doesn't add to it.
- Holding the left stick mirrored, screens facing each other, needs no
  setting: yaw is measured about the true vertical, so left is left for
  both.

## Damp

A quick twist of the stick about its own length, like turning a key, sends
DAMP for the last drum that stick hit. The Hub sends Note Off, and the stick
shows "damp C3".

- **Damp** = twist faster than `damp_dps` (600 °/s) for `damp_ms` (40 ms) in
  one direction. Either direction counts, so each hand can twist its
  natural way.
- Flicks in testing twisted 750–2,050 °/s for ~100 ms. Strokes, rolls and
  bumps reached up to ~890 °/s, and only for 30 ms or less.
- After a damp: no hit for `damp_mute_ms` (100 ms), because in air mode the
  flick's own jolt looked like a stroke 20–60 ms later; and no new damp for
  `damp_refractory_ms` (500 ms), because the twist back comes 170–410 ms
  later.

## The stick's screen and touch

- AXS15231B, 172×640 portrait, over QSPI at 40 MHz. LVGL 9 runs in one task
  on core 0.
- Over QSPI the panel ignores the row address, so **every change redraws
  the whole screen**. LVGL renders it in ten 64-row strips in internal RAM
  (two 22 KB buffers, one drawn while the other is sent). No PSRAM. A frame
  takes about 18–21 ms.
- The screen only redraws when something changes: a hit (a full-screen
  flash for 90 ms), link, battery (every 5 s), mode, or a message.
- **Power-on picker:** the instrument (timpani) and the hand, with the saved
  choice selected. It starts by itself 6 s after the last touch, or on the
  first hit.
- **Touch lock:** while playing, touch isn't even read unless the stick lies
  flat (screen up or down, within ~20°) and still. Hold a finger on the
  screen: a bar appears after 0.3 s, setup opens at 2 s. Setup ignores that
  finger until it's lifted.
- **Setup:** hand, mode (Pad / Air) and sensitivity 1–5. Each tap applies
  and saves at once. It closes on **Done**, after 30 s untouched, or on the
  first hit.
- **Sensitivity** sets the trigger thresholds:

  | Level | 1 | 2 | 3 | 4 | 5 |
  |---|---|---|---|---|---|
  | Pad: impact over | 4.5 g | 3.7 g | 3.0 g | 2.4 g | 1.9 g |
  | Air: downswing over | 560 °/s | 480 °/s | 400 °/s | 350 °/s | 320 °/s |

- Touch has its own I2C bus, read from the screen's task on core 0, so it
  never competes with the IMU.

## The Hub

### USB

TinyUSB runs a composite device on the S3's native USB:

| Interface | Shows up as | Used for |
|---|---|---|
| MIDI | "TimPenny" | notes |
| CDC | `/dev/cu.usbmodem…` (USB 303A:4009) | log and commands (`tools/hub_cmd.py`) |

Because TinyUSB owns the port, the chip's own USB-Serial-JTAG (303A:1001)
only appears in download mode. That's why the first flash needs the BOOT
button, and why `hub_cmd.py --flash` exists: it sends `bootloader`, waits
for the download port, and flashes.

### MIDI

- Channel 1 by default (`chan`). **Program Change 47** (GM Timpani) is sent
  in front of a Note On whenever MIDI has been silent for 2 s or more, in
  the same USB frame. That way an app that opens the port mid-session still
  gets it.
- **HIT** → Note On at the drum's note, with the stick's velocity. Default
  notes G2 (43), C3 (48), D3 (50), E3 (52).
- **DAMP** → Note Off for that drum.
- There's **no automatic Note Off** after a short time: many synths start
  the release at Note Off, which would cut the ring. A safety Note Off comes
  only after `timeout` (8 s).
- Each message is written as one whole USB-MIDI packet. When no app is
  reading, macOS stops taking MIDI and the Hub counts the failed writes as
  `blocked` in `stats`.

### Screens

- **Home:** USB MIDI state, a card per stick (green linked, red lost, grey
  not seen yet, orange when both sticks claim the same hand) with its
  battery, flashing in the drum's colour on every hit. The drum set along
  the bottom.
- **Drums:** tap the drum set. **2 | 3 | 4** for the count; tap a drum for
  the note editor (− / + a semitone, hold to step fast; octave − / +). Each
  change plays the note. **Done** saves; it also saves by itself after
  30 s.
- **Debug:** long-press the "TimPenny Hub" header for link stats, loss and
  latency. Tap to return.

### Power

Hold **PWR** for 3 s ("Keep holding" after 1 s), then let go. At 3 s the Hub
releases its power latch; the held button keeps it powered until you let
go. If it's still on 1.5 s later, it sets the latch again and says so. USB
power also goes through the latch on this board, so it switches off on USB
too. The press that switched it on is ignored.

## Battery

- The stick reads its battery every 5 s for its own screen; each heartbeat
  carries that reading to the Hub. Both use the same voltage-to-% curve
  (`common/tp_proto.c`), so they agree.
- The Hub's cards show an icon and %: white, orange at 20% or less, red at
  10% or less.
- The boards have no charging signal, so on USB the stick reads the
  charger (~4.2 V, about 100%). The % is a rough estimate at light load and
  can read a few % low while the radio and screen draw current. The green
  LED on the stick is the charger's status LED, not a power light.

## What is saved

Everything below is kept in NVS over power off.

| Setting | Set with |
|---|---|
| Hand (Tim / Penny), mode, sensitivity | stick setup screen; `side` |
| Drum count and notes | Hub Drums screen; `drums`, `tune` |
| Detector tweaks (refractory, velocity curve, damp, ...) | stick `det <name> <value>`, then `det save` |
| MIDI channel, program, safety timeout | Hub `chan`, `prog`, `timeout` (saved on each change) |

`det save` keeps only detector settings that differ from the default, by
name, and never those owned elsewhere: mode and sensitivity thresholds
(setup screen) and the drum count and bounds (the Hub). Without `det save`,
a `det` change lasts until the stick restarts, so experiments aren't kept
by accident. `det forget` goes back to the defaults after the next restart.
