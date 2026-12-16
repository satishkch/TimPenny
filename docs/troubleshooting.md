# Troubleshooting

Problems seen while building TimPenny, and what fixes them. Commands are in
[commands.md](commands.md).

- [Flashing and USB](#flashing-and-usb)
- [No sound](#no-sound)
- [Notes arrive late or get lost](#notes-arrive-late-or-get-lost)
- [The stick](#the-stick)
- [The Hub](#the-hub)

## Flashing and USB

**The Hub doesn't show up as a serial port for flashing.** Its USB runs
TinyUSB, so the chip's own flashing port only appears in download mode.
For the first flash, hold **BOOT**, plug in USB, then release BOOT. After
that, `python3 tools/hub_cmd.py --flash` does it without the button.

**After flashing, the Hub stays silent or doesn't show its screen.** After a
flash over the download port it stays in download mode until a real reset.
Unplug and replug it.

**Two boards plugged in, wrong one flashed.** Pass the port with `-p`. The
Hub's port has its serial number in the name; a stick's is 303A:1001. For
the Hub's first flash, unplug the sticks.

**Nothing happens when plugged in.** Check the cable carries data, not only
charge.

## No sound

**FluidSynth runs but nothing plays.** `midi.autoconnect=1` only connects
MIDI devices present when FluidSynth starts. Restart FluidSynth after the
Hub is plugged in, reset or reflashed.

**The Hub's `stats` shows `blocked` climbing.** No app has the TimPenny MIDI
port open. macOS only takes MIDI while an app is reading; until then the
Hub's notes go nowhere. Start the synth.

**GarageBand or Logic plays piano, not timpani.** They ignore Program
Change. Choose a timpani instrument on the track by hand.

**FluidSynth is very quiet.** Its default gain is 0.2; start it with
`-g 1.0`.

**Not sure whether the Hub or the synth is at fault.** Run
`python3 tools/hub_cmd.py "test on"` and `python3 tools/midi_monitor.py`:
if the monitor shows a note every second, the Hub is fine and the problem
is the synth. `test off` stops it.

## Notes arrive late or get lost

**Big delay, 100 ms or more.** Bluetooth speakers add roughly 100–250 ms.
Use wired headphones, powered speakers or the computer's own output. On a
Mac, the audio path itself is about 54 ms on built-in speakers; see the
[latency test](commands.md#latency-test).

**Occasional late or missing notes.** Look at the stick's log: it prints
`slow event … send->cb …` whenever a send takes over 4 ms, a sign of a busy
Wi-Fi channel nearby. Change `TP_WIFI_CHANNEL` in
`common/include/tp_proto.h` (1, 6 and 11 don't overlap) and reflash **all
three** boards. Hub `link` (after `linkreset`) shows missing packets per
stick.

**A stick shows as lost.** It's out of range or off. It relinks by itself
within a second of the next beacon; the debug screen counts dropouts.

## The stick

**"Hold still" doesn't go away.** It needs a full second of no movement.
Lay the stick on the table rather than holding it.

**Hits play the wrong drum.** Point at the middle of your drums and hold
**BOOT** for 1 s to reset straight ahead. Yaw drifts a few degrees a minute
(no magnetometer); hits correct slow drift, but not a big jump.

**Hits missing, doubled, or bumps playing.** Try the sensitivity on the
setup screen, then see [tuning.md](tuning.md#common-fixes).

**Air mode plays when the stick goes up.** It learns which end is the tip
from the first strokes after power-on. Play a few strokes; `det` shows
"tip end".

**Setup won't open.** Touch is ignored while playing. Lay the stick flat
(screen up or down) and still, then hold a finger on the screen for 2 s.

**Battery shows ~100% all the time.** It's on USB: the stick then measures
the charger, not the cell. The boards have no charging signal. The green
LED is the charger's status LED.

**The boot log says `WHO_AM_I = 0x.., expected 0x05` or `no answer at
0x6B`.** The IMU isn't answering where the firmware expects it. Check the board
is the 3.49 **V2** and compare with [pinmap-349.md](pinmap-349.md).

**The boot log shows an I2C timeout on the I/O expander.** About 1 boot in
4 times out on the first write; `board_init` retries and gets through. Only
a problem if it repeats.

**`stats` shows IMU gaps.** A few at boot and when streaming starts are
normal. Steady gaps mean something is competing with the IMU: a higher
`odr`, a longer `poll`, or a firmware change that runs code from flash on
core 1. See [how-it-works.md](how-it-works.md#the-sticks-imu).

## The Hub

**A card is orange.** Both sticks are set to the same hand. They still both
play; change one on its setup screen or with `side`.

**Taps land in the wrong place.** `touchtest on` shows where touches land.
On the test board they landed about 2 mm below the aim; the buttons are
large enough for that.

**The Hub won't switch off.** Hold PWR for 3 s and then **let go**: it
switches off on release, not while held.
