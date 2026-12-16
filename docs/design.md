# Design

The goals, the constraints and the main decisions behind TimPenny, with what
testing showed. How each part works in detail is in
[how-it-works.md](how-it-works.md).

## Goal

A digital timpani practice kit for a young player. Two ESP32-S3 boards are
held like mallets. Each detects strokes with its IMU and sends hit events
over ESP-NOW to a third ESP32-S3, the Hub, which plugs into a Mac or
Raspberry Pi as a class-compliant USB-MIDI device. The computer plays
sampled timpani.

**Targets**

| Target | Measured |
|---|---|
| Motion to MIDI out under 10 ms (pad mode) | mean 2.6 ms, sd 0.9 ms (stick hit detected → Hub MIDI out) |
| Under 1% packet loss at 3 m | 0% at close range; 0.02% of heartbeats missed at ~30 m |
| No missed hits on alternating rolls at ~12 strokes/s | no doubles or misses in roll captures; the 70 ms refractory allows ~14/s per stick |
| Under 20 ms end to end, including the synth | not met on a Mac: ~59 ms on MacBook speakers, ~54 ms of it the Mac's audio path |

## Names

**TimPenny** sounds like "timpani" said aloud. The left mallet is **Tim**,
the right is **Penny**, and the receiver is the **Hub**. The name lives in
one place, `PROJECT_NAME` in `common/include/timpenny.h`, along with the
stick names; USB descriptors, radio names and screens all use it.

## Hardware

**Sticks (×2): Waveshare ESP32-S3-Touch-LCD-3.49 V2.** QMI8658 6-axis IMU,
172×640 AXS15231B display and touch (QSPI), TCA9554 I/O expander, Li-ion
charger. Use V2 only: V1 has a different backlight pin. Board facts that
shape the firmware (all in [pinmap-349.md](pinmap-349.md)):

- **Power latch.** On battery the board stays on only while TCA9554 EXIO6
  is high, so it's set first thing at boot.
- **The IMU's interrupts go through the TCA9554**, not to a GPIO, which
  costs an extra I2C read per sample. So the firmware polls on a timer.
- The IMU shares an I2C bus with the RTC, codecs and expander; touch has
  its own bus, so touch reads never compete with IMU reads.

**Hub (×1): Waveshare ESP32-S3-Touch-LCD-1.54.** USB-C goes straight to the
S3's native USB with no UART bridge, which USB-MIDI needs. 240×240
touchscreen. See [pinmap-154.md](pinmap-154.md).

**Toolchain:** ESP-IDF v5.5.2, with LVGL, the display and touch drivers,
`esp_io_expander_tca9554` and `esp_tinyusb` from the component manager.

## Architecture

```
common/     PROJECT_NAME, packet format (tp_proto), hit detector (tp_hitdet), host tests
stick/      one firmware for both sticks; the hand is a saved setting
receiver/   the Hub: ESP-NOW → USB-MIDI, touchscreen, console
tools/      Python: capture, plot, replay, MIDI monitor, latency test, practice
docs/       pin maps, host audio setup, these guides
```

Both sticks run the same build; the hand is chosen on the stick's screen and
saved. The detector is plain C in `common/`, so the computer can replay
captures through exactly the code the stick runs.

## Protocol

ESP-NOW on a fixed channel, no access point. One packed struct: magic,
protocol version, stick id, sequence number, event type (`HIT`, `DAMP`,
`DRUM_SELECT`, `HEARTBEAT`, `BATTERY`, `HUB_BEACON`), drum, velocity, stick
timestamp, and peak values for debugging.

- **Reliability.** Broadcast ESP-NOW gets no ACKs or retries. So the Hub
  broadcasts a beacon, sticks learn its address from it and send unicast
  (hardware ACKs and retries), and each HIT and DAMP goes out up to 3 times
  with the same sequence number. The Hub drops duplicates by stick and
  sequence, and tells a restarted stick from a resend by its clock.
- **Heartbeats** every 500 ms give link status, loss, battery and clock
  sync, from which the Hub reports motion-to-MIDI latency and jitter.
- **The beacon carries the drum set**, so the Hub is the one place it's
  set, with no extra message.

## Decisions and what testing showed

| Decision | Why |
|---|---|
| Poll the IMU every 300 µs rather than use its interrupt | The interrupt is behind the I/O expander. 500 µs polling lost samples with the radio on; 300 µs lost none at normal traffic |
| IMU locking mode | Without it about 1 read in 2,000 mixed two samples |
| IMU task alone on core 1; flash in QIO with a 32 KB instruction cache | Screen drawing on core 0 starved the IMU through the shared flash cache and lost 25% of samples |
| Velocity from swing speed, not impact size | Pad hits can clip the accelerometer at 16 g; the gyro doesn't clip |
| Drum by yaw (pointing left / right) | Roll and pitch didn't separate the drums in captures; yaw did cleanly. It drifts without a magnetometer, so hits track slow drift and BOOT re-zeros it |
| Yaw from the full orientation, not summed turn rate | Summing crept ~15° per stroke, because a stroke swings and twists at once |
| No jerk gate in pad mode | Pillow strokes build over ~30 ms with no spike; the gate rejected 19 of 20 |
| Refractory 70 ms | Rebounds re-crossed the threshold 30 ms after a hit |
| Damp by twist flick | The palm covers the screen while playing, so touch can't be used. Flicks (750–2,050 °/s) are far from anything strokes do (≤ 890 °/s, briefly) |
| Touch locked while playing | Same reason: only read when the stick lies flat and still |
| No automatic Note Off | Many synths start the release at Note Off, which would cut the ring; a long safety timeout only |
| Program Change before a note after 2 s of silence | macOS drops MIDI sent while no app is reading, so a Program Change at connect is usually lost |
| Wi-Fi channel 11 | In testing, 0 sends over 4 ms, against 15 on channel 1 and 39 on channel 6 |
| Reboot-to-bootloader over the Hub's CDC port | TinyUSB takes the native USB, so otherwise every flash needs the BOOT button |

## Safety and mechanics

Each stick holds a Li-ion cell that will be hit thousands of times. Put each
board in an enclosure with the cell padded and held in place, with no
exposed edges, and play on a soft pad or pillow rather than a hard surface.
Check weight and balance in the player's hand.

## If motion sensing isn't reliable enough

A piezo sensor under each of two practice pads, wired to the Hub's ADC, is
cheap, has almost no latency, needs no batteries and makes drum choice
trivial. The sticks would then only add velocity.

## Not built yet

- Local sound on the stick through its ES8311 codec.
- Automatic Wi-Fi channel selection.
- Persistent pairing between sticks and a Hub (they pair from the beacon on
  every start).
- The Hub's + / − buttons.
- Instruments other than timpani.
