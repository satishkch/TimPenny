# Commands and tools

Both boards take text commands over USB, and the Python tools in `tools/`
wrap them. Install the tools' packages once:

```bash
python3 -m venv .venv && .venv/bin/pip install -r tools/requirements.txt
```

Then use `.venv/bin/python` (or `source .venv/bin/activate`) for everything
below. Port names vary: `ls /dev/cu.usbmodem*` lists them. The Hub's port
has its serial number in the name; a stick's is the 303A:1001 one.

- [Stick commands](#stick-commands)
- [Hub commands](#hub-commands)
- [Buttons](#buttons)
- [Tools](#tools)

## Stick commands

Send one with `python3 tools/stick_cmd.py <command>` (add `--port` when both
sticks are plugged in), or type them in `idf.py monitor`.

### Playing and detector

| Command | Does |
|---|---|
| `det` | every detector setting, what's saved, and whether the stick is calibrated |
| `det <name> <value>` | change one, e.g. `det refractory_ms 75` (until restart) |
| `det save` / `det forget` | keep the changes over power off / back to defaults after restart |
| `side [left\|right]` | show or set (and save) the hand: left = Tim, right = Penny |
| `instrument` | show the instrument (timpani) |
| `angles` | current roll, pitch, yaw |
| `home` | straight ahead = here (same as holding BOOT 1 s) |
| `recal` | forget bias and orientation; hold still 1 s |
| `dettime` | slowest detector step since last asked |
| `thr <mg>`, `refr <ms>` | shortcuts for `det impact_mg` and `det refractory_ms` |

The settings `det` lists are explained in [tuning.md](tuning.md#detector-settings).

### IMU and logging

| Command | Does |
|---|---|
| `stats` | IMU samples, gaps, timestamp glitches, I2C errors, slowest read |
| `info` | firmware, board and IMU details |
| `csv` / `bin` / `stop` | stream raw samples as text or binary / stop (`log_imu.py` does this for you) |
| `odr <448\|897\|1794>` | IMU rate in Hz. 1794 is near the I2C limit and will show gaps |
| `poll <us>` | poll period (default 300) |
| `off` | switch the stick off (on battery) |

### Radio

| Command | Does |
|---|---|
| `link` | Hub MAC, beacons heard, packets sent / ok / failed / resent, slowest send |
| `hit [drum] [vel]` | send a fake hit, to test the link without a stroke |
| `damp [drum]` | send a damp |
| `hb <ms>` | heartbeat period, 10–5000 (default 500); short = more traffic for loss tests |
| `imuhits on\|off` | whether detected hits go to the Hub (on by default) |

### Screen

| Command | Does |
|---|---|
| `screen` | frames drawn and the slowest frame since last asked |
| `screen test <s>` | redraw nonstop for `<s>` seconds (a worst case for the IMU) |
| `screen test <s> nospi` | the same, render only, no transfer to the panel |
| `screen blink <s>` | whole screen white for half of every second |

## Hub commands

Send one with `python3 tools/hub_cmd.py "<command>"`. `hub_cmd.py --listen`
streams the log, including a line per hit with its latency.

| Command | Does |
|---|---|
| `stats` | USB state, MIDI channel, note ons / offs, timeouts, `dropped` (USB not mounted), `blocked` (no app reading), uptime, last reset reason |
| `link` | per stick: linked / lost, RSSI (now and weakest), received / missing / duplicates / restarts, dropouts, longest silence, clock sync, battery, latency |
| `linkreset` | zero the link counters (before a loss test) |
| `drums [2-4]` | show or set the number of drums (saved) |
| `tune [drum note]` | show or set a drum's MIDI note (saved) |
| `chan <1-16>`, `prog <0-127>`, `timeout <ms>` | MIDI channel, program, Note Off safety timeout (saved) |
| `test on\|off` | a test note every second, alternating drums |
| `note <n> [vel]`, `off <n>`, `alloff` | manual notes |
| `touchtest on\|off` | crosses to tap, and a dot where the finger lands |
| `keys` | the button pins, live |
| `reboot`, `bootloader` | restart, or restart into download mode |

## Buttons

| Where | Press | Does |
|---|---|---|
| Stick BOOT | short | a marker in a capture |
| Stick BOOT | hold 1 s | straight ahead = here |
| Stick PWR | hold 2 s on battery | off |
| Hub PWR | hold 3 s, let go | off |

## Tools

| Tool | Does |
|---|---|
| `hub_cmd.py` | Hub commands; `--flash` reboots the Hub into download mode and flashes it |
| `stick_cmd.py` | stick commands; `--port`, `--wait` |
| `midi_monitor.py` | print the Hub's MIDI with host timestamps; `--list` shows the ports |
| `log_imu.py` | capture a stick's raw IMU stream to CSV, printing each hit live |
| `plot_imu.py` | plot a capture with its hits and markers |
| `replay.py` | run a capture through the stick's own detector |
| `latency_audio.py` | end-to-end latency by microphone |
| `practice.py` | metronome that scores each hit early or late |

Capturing and replaying are covered in [tuning.md](tuning.md).

### Practice

```bash
python3 tools/practice.py                    # 80 bpm, 4/4, until Ctrl-C
python3 tools/practice.py --bpm 100 --bars 8
python3 tools/practice.py --bpm 60 --sub 2   # score eighth notes
```

- The click is a wood block played by FluidSynth (GM drums, channel 10):
  high on beat 1, low on the others. One bar of count-in isn't scored. You
  hear the click and the timpani through the same audio path, with the same
  delay.
- Each hit is matched to the nearest beat (or eighth, triplet or sixteenth
  with `--sub`). One line per hit: bar and beat, drum, velocity, the error
  in ms and a meter. Green within ±15 ms (`--tight`), yellow within ±35 ms
  (`--ok`), red beyond.
- `--latency-ms` (default 59) is taken off each hit, so 0 ms means the stick
  touched the pad as you heard the click. Measure yours with the latency
  test below; if everything that feels on time shows early or late by the
  same amount, change it by that much.
- At the end: average error (rushing or dragging), steadiness (sd), and how
  many hits were on time, early or late, per drum when more than one was
  played. `--out file.csv` keeps every hit.

### Latency test

One microphone hears both the stick hitting the pad and the timpani from
the speaker. The gap is the latency you actually hear; the mic's own delay
cancels out.

1. Start FluidSynth after the Hub is plugged in ([host-audio-mac.md](host-audio-mac.md)).
   Use a wired speaker, not Bluetooth.
2. Make notes short, so each hit starts in quiet:

   ```bash
   python3 tools/hub_cmd.py "timeout 300"
   ```

3. Put the pad next to the microphone and play single strokes about once a
   second:

   ```bash
   python3 tools/latency_audio.py record --out captures/latency.wav
   ```

4. Put the timeout back:

   ```bash
   python3 tools/hub_cmd.py "timeout 8000"
   ```

`latency_audio.py analyze captures/latency.wav --plot` shows where it found
each sound. Per hit it uses the Hub's Note On as an anchor, finds the
timpani as the rise of the 1–12 kHz band after it (on a 3 ms smoothed
envelope, at 5% of the rise), and the stick as the sound on the pad just
before.

On MacBook speakers this measured a median of **59 ms**: about 5 ms is
TimPenny (detection, radio, Hub, USB) and about 54 ms is the Mac's audio
path. FluidSynth's buffer size didn't change it.
