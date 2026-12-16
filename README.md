# TimPenny — Poor Dad's Drums

<p align="center"><img src="docs/images/hero.webp" alt="A child plays four virtual timpani with a glowing sensor stick in each hand. A small Hub box on the table is plugged into a Raspberry Pi, and a speaker plays the sound." width="820"></p>

A digital timpani practice kit. Two ESP32-S3 boards are held like timpani
mallets: **Tim** (left hand) and **Penny** (right hand). Each one feels its
strokes with an IMU and sends them over ESP-NOW to the **Hub**. The Hub
plugs into a Mac or Raspberry Pi as a class-compliant **USB-MIDI** device,
and the computer plays sampled timpani.

You choose the drum by where the stick points when you hit: 2, 3 or 4 drums
in an arc in front of you. You damp a drum with a quick twist of the wrist.
The name is a pun: say "TimPenny" aloud and it sounds like "timpani".

```mermaid
flowchart LR
    T["Tim<br/>left stick<br/>IMU + screen"] -- "ESP-NOW<br/>hit / damp" --> H
    P["Penny<br/>right stick<br/>IMU + screen"] -- "ESP-NOW<br/>hit / damp" --> H
    H["Hub<br/>ESP-NOW → USB-MIDI<br/>touchscreen"] -- "USB-MIDI<br/>Note On / Off" --> C["Mac or Pi<br/>FluidSynth +<br/>timpani SoundFont"]
    C --> S(("🔊"))
    H -. "beacon: drum set,<br/>clock sync" .-> T
    H -.-> P
```

## Contents

- [Features](#features)
- [Hardware](#hardware)
- [Setup](#setup)
  1. [Install the toolchain](#1-install-the-toolchain)
  2. [Build and flash the Hub](#2-build-and-flash-the-hub)
  3. [Build and flash the sticks](#3-build-and-flash-the-sticks)
  4. [Set up sound on the computer](#4-set-up-sound-on-the-computer)
  5. [Install the Python tools](#5-install-the-python-tools-optional)
  6. [First play](#6-first-play)
- [Using it](#using-it)
- [Practice and measuring tools](#practice-and-measuring-tools)
- [Performance](#performance)
- [Documentation](#documentation)
- [Repository layout](#repository-layout)
- [Project status](#project-status)
- [Known limits](#known-limits)
- [License](#license)

## Features

- **Hits from the stick's motion.** In **pad mode** (the default) you strike
  a practice pad or a pillow. **Air mode** plays a downswing without
  touching anything. Velocity (1–127) comes from how fast the stick swings
  just before the impact.
- **Drum by pointing.** 2, 3 or 4 drums, chosen by the stick's left/right
  angle (yaw) when you hit. "Straight ahead" is set with one button, and
  slow gyro drift is tracked out while you play.
- **Damp** with a twist flick of the wrist after a hit. Either direction
  works, so the left and right hands can each twist their natural way. The
  Hub sends Note Off.
- **Fast, reliable radio.** About **2 ms** from the stick's hit to MIDI out.
  Unicast ESP-NOW with hardware ACKs, up to 3 sends per hit, and duplicates
  dropped. 0% loss at close range in testing.
- **Hub touchscreen:** a home screen with both sticks' link and battery, a
  flash on every hit, and a Drums screen to pick the count and tune each
  drum's note.
- **Stick screen:** hand, link, battery, the drum just hit and its velocity.
  The touchscreen locks while you play.
- **Settings kept over power off:** hand, mode, sensitivity, drum set, MIDI
  channel, and detector tweaks.
- **Tools:** a practice metronome that scores each hit early or late in ms,
  a microphone-based end-to-end latency test, IMU capture and replay for
  tuning, and a MIDI monitor.

## Hardware

| Part | Board | Notes |
|---|---|---|
| **Tim, Penny** (×2) | [Waveshare ESP32-S3-Touch-LCD-3.49 **V2**](https://docs.waveshare.com/ESP32-S3-Touch-LCD-3.49/Resources-And-Documents) | QMI8658 IMU, 172×640 touchscreen, Li-ion battery and charger. **Use V2**: V1 has a different backlight pin. Pins: [docs/pinmap-349.md](docs/pinmap-349.md) |
| **Hub** (×1) | Waveshare ESP32-S3-Touch-LCD-1.54 | 240×240 touchscreen (CST816S touch). USB-C goes straight to the S3's native USB, which is needed for USB-MIDI. Pins: [docs/pinmap-154.md](docs/pinmap-154.md) |
| Practice pad or pillow | any | for pad mode |
| A Mac or a Raspberry Pi 4/5 | | plays the sound |
| USB-C data cables | | not charge-only |

A small Li-ion cell on each stick lets it play untethered. The Hub runs from
the computer's USB.

## Setup

### 1. Install the toolchain

The firmware builds with **ESP-IDF v5.5.2**. Follow Espressif's
[install guide](https://docs.espressif.com/projects/esp-idf/en/v5.5.2/esp32s3/get-started/index.html),
then in every new terminal:

```bash
. ~/esp/esp-idf-5.5/export.sh
```

Components (LVGL 9, display and touch drivers, TinyUSB, the I/O expander)
come from the ESP component manager on the first build. No manual downloads
are needed.

```bash
git clone https://github.com/satishkch/TimPenny.git
cd TimPenny
```

### 2. Build and flash the Hub

The Hub's USB port runs TinyUSB (MIDI + a debug serial port). So the
**first** flash needs download mode:

1. Hold **BOOT** on the 1.54 board, plug in USB, then release BOOT.
2. Build and flash (the port name varies; `ls /dev/cu.usbmodem*` lists them):

   ```bash
   cd receiver
   idf.py -p /dev/cu.usbmodemXXXX flash
   ```

3. Unplug and replug the Hub. It shows the home screen, and the computer
   sees a MIDI device called **TimPenny**.

After that, no button is needed. This reboots the Hub into download mode,
flashes, and restarts it:

```bash
python3 tools/hub_cmd.py --flash
```

### 3. Build and flash the sticks

Both sticks run the **same firmware**. Each stick becomes Tim or Penny
from a choice on its own screen.

```bash
cd stick
idf.py -p /dev/cu.usbmodemXXXX flash
```

Flash the second stick the same way. With both plugged in, pick each one's
port with `-p`.

### 4. Set up sound on the computer

The Hub sends standard MIDI on channel 1:

- **Program Change 47 (Timpani)** before the first note, and again after a
  pause;
- **Note On** per hit, at the drum's note;
- **Note Off** on a damp.

Any General MIDI synth that follows Program Change plays timpani with no
setup.

**Mac** (tested), full guide in [docs/host-audio-mac.md](docs/host-audio-mac.md):

```bash
brew install fluid-synth
# download the free GeneralUser GS SoundFont into ~/SoundFonts, then
# with the Hub plugged in FIRST:
fluidsynth -a coreaudio -m coremidi -o midi.autoconnect=1 -g 1.0 ~/SoundFonts/GeneralUser-GS.sf2
```

Restart FluidSynth after the Hub is unplugged, reset or reflashed:
autoconnect only links devices present when it starts.

**Raspberry Pi**: FluidSynth as a service from boot, and a udev rule that
reconnects the Hub on plug-in. Two setups: **Lite** (FluidSynth straight to
the sound card; written, not yet tried) and **with the desktop** (through
PipeWire; tried on a Pi 4, with `timpenny-audio` to switch between the
3.5 mm jack and a Bluetooth speaker). See
[docs/host-audio-pi.md](docs/host-audio-pi.md).

### 5. Install the Python tools (optional)

The practice tool, latency test, MIDI monitor and capture tools need
Python 3:

```bash
pip3 install -r tools/requirements.txt
```

### 6. First play

1. **Plug the Hub into the computer** and start FluidSynth.
2. **Switch on Tim.** On the power-on screen, tap **Left - Tim** (only the
   first time; it remembers). It starts by itself after 6 s.
3. **"Hold still":** lay the stick down for a moment, pointing straight
   ahead. That calibrates the gyro (about 1 s).
4. **Point at the middle of your drums and hold BOOT for 1 s.** That sets
   "straight ahead" (the screen says so).
5. **Hit the pad.** The stick's badge flashes the drum, the Hub's card
   flashes in the drum's colour, and you hear timpani.
6. Do the same with **Penny** (tap **Right - Penny**).
7. On the Hub, tap the drums at the bottom of the home screen to choose
   **2, 3 or 4 drums** and their notes. The sticks pick up the change
   within 0.2 s.

## Using it

### The stick

<p align="center"><img src="docs/images/grip.webp" alt="Holding the sticks: Tim in the left hand and Penny in the right, screens facing inward toward each other" width="520"></p>

<p align="center"><img src="docs/images/stick-screens.svg" alt="Stick screens: power-on picker, playing screen, setup" width="620"></p>

| To | Do |
|---|---|
| Choose the drum | Point the stick at it when you hit. The drums are spread left to right around "straight ahead". |
| Set "straight ahead" | Point at the middle of the drums and hold **BOOT** for 1 s. |
| Damp the drum | After a hit, twist the wrist quickly along the stick, like turning a key. |
| Open setup | Lay the stick flat and still, then hold a finger on the screen for 2 s. |
| Close setup | Tap **Done**, hit something, or wait 30 s. |

<p align="center"><img src="docs/images/damp.webp" alt="Damping in three steps: hit, twist the wrist around the stick's own axis like turning a key, and the note stops" width="760"></p>

**Setup** has the hand (Tim/Penny), the mode (Pad/Air) and the sensitivity:
1 means hard strokes only, 5 the lightest touch, and 3 is the default.

Drum ranges, measured from "straight ahead":

<p align="center"><img src="docs/images/drum-arc.webp" alt="Seen from above: four drums in an arc in front of the player, red, blue, green and gold from left to right, with an arrow pointing straight ahead" width="560"></p>

| Drums | Ranges |
|---|---|
| 2 | left of 0° / right of 0° |
| 3 | left of −27° / middle / right of +28° |
| 4 | split at −40°, 0°, +40° (outer drums ~120° apart) |

### The Hub

<p align="center"><img src="docs/images/hub-screens.svg" alt="Hub screens: home, drums, note editor" width="820"></p>

- **Home:** green card = linked, red = lost, grey = not seen yet, orange =
  both sticks set to the same hand. Each card shows its stick's battery and
  flashes the drum's colour and note on every hit.
- **Drums:** tap **2 | 3 | 4** for the count, and tap a drum to tune it.
  **Done** saves. The default notes are G2, C3, D3 and E3.
- **Debug screen:** long-press the "TimPenny Hub" header for link stats,
  packet loss and latency. Tap to return.
- **Power:** hold the **PWR** button for 3 s, then let go to switch off.

### Consoles (optional)

Both boards take text commands over USB.

**Hub**, via `python3 tools/hub_cmd.py "<command>"`:

| Command | Does |
|---|---|
| `stats` | USB, MIDI counters, safety timeout, uptime, last reset reason |
| `link` | each stick: link, RSSI, loss, battery, motion-to-MIDI latency |
| `drums [2-4]`, `tune <drum> <note>` | drum count and notes (saved) |
| `chan <1-16>`, `prog <0-127>`, `timeout <ms>` | MIDI channel, program, the Note Off safety timeout (saved) |
| `test on\|off` | a test note every second |
| `reboot`, `bootloader` | restart, or restart into download mode |

**Stick**, via `python3 tools/stick_cmd.py <command>` (`--port` when two are
plugged in):

| Command | Does |
|---|---|
| `det` | all hit-detector settings, and which are saved |
| `det <name> <value>` | change one, for example `det refractory_ms 75` |
| `det save` / `det forget` | keep the changes over power off / go back to defaults |
| `stats` | IMU samples and timing gaps |
| `help` | everything else |

## Practice and measuring tools

| Tool | What it does |
|---|---|
| `tools/practice.py` | A metronome (wood block via FluidSynth) that scores every hit early or late in ms, with a summary for rushing, dragging and steadiness. `--bpm`, `--sub 2` for eighths, `--out` to save. |
| `tools/latency_audio.py` | End-to-end latency by microphone: hears the stick hit the pad, then the timpani from the speaker. |
| `tools/midi_monitor.py` | Prints the Hub's MIDI messages. |
| `tools/log_imu.py`, `plot_imu.py` | Capture a stick's raw IMU stream to CSV and plot it. |
| `tools/replay.py` | Runs a capture through the stick's own hit detector (the same C code, via ctypes) to tune settings on the computer. |
| `tools/hub_cmd.py`, `stick_cmd.py` | Send console commands; `hub_cmd.py --flash` reflashes the Hub. |

```bash
python3 tools/practice.py --bpm 70
```

## Performance

| Path | Measured |
|---|---|
| Stick hit detected → Hub MIDI out (radio + Hub) | mean **2.6 ms**, sd 0.9 ms |
| Packet loss, sticks within a few metres | **0%** |
| Stick on the pad → timpani heard from MacBook speakers | median **59 ms** |

On a Mac, about 54 ms of that is the Mac's own audio path. FluidSynth's
buffer size doesn't change it. Wired headphones, a USB audio interface or a
Raspberry Pi should do better, but haven't been measured yet. To measure
your own setup, see the [latency test](docs/commands.md#latency-test).

## Documentation

| Guide | For |
|---|---|
| [how-it-works.md](docs/how-it-works.md) | The radio link, IMU, hit detector, damp, screens, Hub and saved settings |
| [commands.md](docs/commands.md) | Every stick and Hub console command, the buttons, and the Python tools |
| [tuning.md](docs/tuning.md) | Recording strokes, replaying them and changing detector settings |
| [troubleshooting.md](docs/troubleshooting.md) | Flashing, no sound, late or lost notes, stick and Hub problems |
| [bring-up.md](docs/bring-up.md) | A checklist for newly built boards |
| [design.md](docs/design.md) | Goals, targets, protocol and the main design decisions |
| [host-audio-mac.md](docs/host-audio-mac.md), [host-audio-pi.md](docs/host-audio-pi.md) | Sound on a Mac or Raspberry Pi |
| [pinmap-349.md](docs/pinmap-349.md), [pinmap-154.md](docs/pinmap-154.md) | Every pin used on the stick and Hub boards, with sources |

## Repository layout

| Folder | Contents |
|---|---|
| `common/` | Shared by all firmware: `PROJECT_NAME` and names (`timpenny.h`), the packet format (`tp_proto`), the hit detector (`tp_hitdet`), host unit tests |
| `stick/` | Firmware for the mallets: IMU task, detector, radio, screen and touch UI, settings |
| `receiver/` | Firmware for the Hub: ESP-NOW link, USB-MIDI, touchscreen UI, power button, console |
| `tools/` | Python tools (above); `tools/pi/` has the Raspberry Pi scripts and service |
| `docs/` | Guides (below), pin maps, host audio setup, illustrations |

The name lives in one place, `PROJECT_NAME` in
`common/include/timpenny.h`. USB descriptors, radio names and the screens
all use it.

Host unit tests for the shared C code:

```bash
cc -I common/include common/tp_hitdet.c common/test/test_hitdet.c -lm -o /tmp/t && /tmp/t
cc -I common/include common/tp_proto.c common/test/test_proto.c -o /tmp/p && /tmp/p
```

## Project status

Everything above works on the hardware. Still to check: 3- and 4-drum
ranges in real playing, battery % over a long session, and the Raspberry Pi
Lite setup (the desktop setup plays on a Pi 4).

## Known limits

- **Yaw drifts** (the boards have no magnetometer). The detector tracks slow
  drift, but re-point and hold BOOT now and then.
- **Battery %** is estimated from voltage. On USB it reads the charger
  (~100%); the boards have no charging signal.
- The Hub's physical **+ / −** buttons aren't used yet.
- About 59 ms of sound delay on MacBook speakers (see
  [Performance](#performance)). A Bluetooth speaker adds roughly
  100-250 ms more: use a wired output for practice.

## License

MIT. See [LICENSE](LICENSE).
