# Hearing timpani on a Raspberry Pi

> **Status.** The **desktop** setup ([B](#b-raspberry-pi-os-with-the-desktop))
> was tried on a Pi 4 Model B with Raspberry Pi OS 13 (trixie): the Hub
> connects, and timpani plays from the 3.5 mm jack and from a Bluetooth
> speaker. Not yet confirmed there: the plug-in reconnect rule and
> `timpenny-audio`. The **Lite** setup ([A](#a-raspberry-pi-os-lite)) is
> written from the FluidSynth and ALSA docs and not yet tried. Please report
> what needed changing.

A Pi turns the Hub into a stand-alone instrument: Hub → Pi (USB) → speaker, no
computer to start. The Pi runs FluidSynth as a service from boot, and connects
to the Hub whenever it is plugged in.

The Hub is the same USB-MIDI device as on the Mac (**TimPenny**, channel 1,
Program Change 47 Timpani, Note On per hit, Note Off on a damp). The Hub also
powers from the Pi's USB port.

## What you need

- Raspberry Pi 4 or 5 with Raspberry Pi OS, either:
  - **Lite**, no desktop: FluidSynth gets the sound card to itself, for the
    lowest delay. Follow [A](#a-raspberry-pi-os-lite).
  - **with the desktop**: its PipeWire sound system holds the sound card, so
    FluidSynth plays through PipeWire. Follow
    [B](#b-raspberry-pi-os-with-the-desktop).

  Not sure which? `dpkg -l | grep -cE '^ii +(raspberrypi-ui-mods|labwc|wayfire)'`
  prints 0 on Lite.
- Audio out:
  - Pi 4: the 3.5 mm jack works but is noisy;
  - Pi 5: no jack, so HDMI or a USB sound card;
  - either: a cheap **USB sound card** is the best choice.
  - Bluetooth works with the desktop setup, but adds about 100-250 ms of
    delay (see [Choosing the speaker](#choosing-the-speaker)).
- A speaker or amplifier.
- A **USB data cable** for the Hub. A charge-only cable lights the Hub's
  screen but it says "USB MIDI not connected".

## A: Raspberry Pi OS Lite

1. Install FluidSynth and the ALSA tools:

   ```bash
   sudo apt update && sudo apt install -y fluidsynth alsa-utils
   ```

2. Get a SoundFont. Copy GeneralUser GS from the Mac (same file as the Mac
   setup), run on the Mac:

   ```bash
   scp ~/SoundFonts/GeneralUser-GS.sf2 pi@raspberrypi.local:
   ```

   Then on the Pi:

   ```bash
   sudo mkdir -p /usr/local/share/soundfonts && sudo mv ~/GeneralUser-GS.sf2 /usr/local/share/soundfonts/
   ```

   (Without the Mac: `sudo apt install fluid-soundfont-gm` gives FluidR3 GM at
   `/usr/share/sounds/sf2/FluidR3_GM.sf2`; use that path below instead.)

3. Find the sound card's name:

   ```bash
   aplay -l
   ```

   Note the name after `card N:`. Examples: `Headphones` (Pi 4 jack),
   `vc4hdmi0` (HDMI), `Device` (a typical USB card). The device is then
   `hw:CARD=<name>`, e.g. `hw:CARD=Device`.

4. Check sound before the service. Run this, then at the `>` prompt type
   `noteon 0 48 100`; you should hear a piano (Program 0). Type `quit` to stop.

   ```bash
   fluidsynth -a alsa -o audio.alsa.device=hw:CARD=Device -g 0.8 /usr/local/share/soundfonts/GeneralUser-GS.sf2
   ```

   If `hw:` says the format is not supported, use `plughw:CARD=Device`
   instead (ALSA converts the format; a little more CPU).

5. Install the service. Replace `pi` with your user name and `Device` with
   your card:

   ```bash
   sudo tee /etc/systemd/system/timpenny-synth.service >/dev/null <<'EOF'
   [Unit]
   Description=TimPenny timpani synth (FluidSynth)
   After=sound.target

   [Service]
   User=pi
   Group=audio
   ExecStart=/usr/bin/fluidsynth -is -a alsa -m alsa_seq \
       -o audio.alsa.device=hw:CARD=Device \
       -r 48000 -z 64 -c 2 -g 0.8 \
       -o midi.autoconnect=1 -o synth.polyphony=64 \
       /usr/local/share/soundfonts/GeneralUser-GS.sf2
   LimitRTPRIO=95
   LimitMEMLOCK=infinity
   Restart=on-failure
   RestartSec=2

   [Install]
   WantedBy=multi-user.target
   EOF
   sudo systemctl daemon-reload
   sudo systemctl enable --now timpenny-synth
   ```

6. Reconnect on plug-in. Autoconnect only links devices present when
   FluidSynth starts (same as on the Mac), so restart the service whenever
   the Hub appears:

   ```bash
   sudo tee /etc/udev/rules.d/90-timpenny.rules >/dev/null <<'EOF'
   ACTION=="add", SUBSYSTEM=="sound", KERNEL=="midiC*D*", ATTRS{product}=="TimPenny", RUN+="/usr/bin/systemctl --no-block restart timpenny-synth.service"
   EOF
   sudo udevadm control --reload
   ```

   The rule fires once per plug-in, and also after a Hub reset or reflash.

## B: Raspberry Pi OS with the desktop

The desktop's PipeWire owns the sound card, so FluidSynth plays through
PipeWire and runs as **your own user's** service (PipeWire is per user). The
files are in [`tools/pi/`](../tools/pi). Copy them from the Mac first (use
your Pi's user and host names):

```bash
scp tools/pi/* ~/SoundFonts/GeneralUser-GS.sf2 <user>@<pi-name>.local:
```

Then on the Pi:

1. Install FluidSynth, and check it can play through PipeWire (`pipewire`
   must be in the list):

   ```bash
   sudo apt update && sudo apt install -y fluidsynth alsa-utils
   fluidsynth -a help 2>&1 | grep -iE 'pipewire|pulse'
   ```

2. Put the SoundFont and scripts in place:

   ```bash
   sudo mkdir -p /usr/local/share/soundfonts && sudo mv ~/GeneralUser-GS.sf2 /usr/local/share/soundfonts/
   sudo install -m 755 ~/timpenny-audio ~/timpenny-connect /usr/local/bin/
   ```

3. Choose the output. With no screen plugged in, the only one listed is the
   jack (`bcm2835`); a connected Bluetooth speaker shows as `bluez_output`.
   The jack may start **muted**; this unmutes it:

   ```bash
   timpenny-audio status
   timpenny-audio
   ```

4. Test by hand. At the `>` prompt type `prog 0 47`, then
   `noteon 0 45 110`: a timpani hit. `quit` to stop.

   ```bash
   fluidsynth -a pipewire -g 0.8 /usr/local/share/soundfonts/GeneralUser-GS.sf2
   ```

5. Install the service, and let it start at boot without a login:

   ```bash
   mkdir -p ~/.config/systemd/user && mv ~/timpenny-synth.service ~/.config/systemd/user/
   systemctl --user daemon-reload
   systemctl --user enable --now timpenny-synth
   sudo loginctl enable-linger "$USER"
   systemctl --user status timpenny-synth --no-pager
   ```

   `PIPEWIRE_LATENCY=128/48000` in the service asks PipeWire for about
   2.7 ms of buffering (its default is ~21 ms). If it clicks, use
   `256/48000`, then `systemctl --user daemon-reload && systemctl --user restart timpenny-synth`.

6. Reconnect on plug-in. Unlike A, this links the Hub to the running synth
   instead of restarting it:

   ```bash
   sudo tee /etc/udev/rules.d/90-timpenny.rules >/dev/null <<'EOF'
   ACTION=="add", SUBSYSTEM=="sound", KERNEL=="midiC*D*", ATTRS{product}=="TimPenny", RUN+="/usr/bin/systemd-run --no-block /usr/local/bin/timpenny-connect"
   EOF
   sudo udevadm control --reload
   ```

   Check: unplug and replug the Hub, wait 3 s, and `aconnect -l` should show
   `TimPenny` `Connected To:` `FLUID Synth`.

### Switching between the jack and Bluetooth

`timpenny-audio` (from [`tools/pi/timpenny-audio`](../tools/pi/timpenny-audio)):

| Command | Does |
|---|---|
| `timpenny-audio` or `auto` | Bluetooth if the speaker is connected, else the jack |
| `timpenny-audio bt` | Bluetooth; connects a paired speaker and marks it trusted, so it reconnects by itself |
| `timpenny-audio aux` | The jack, even with the speaker connected |
| `timpenny-audio status` | The outputs; `*` is the one in use |

The Pi 4's jack can't sense a plugged-in cable, so "auto" goes by the
speaker. After `auto` or `bt` picks Bluetooth, PipeWire keeps following it:
sound falls back to the jack when the speaker switches off, and returns when
it reconnects. `aux` pins the jack until `auto` or `bt`.

Pair a speaker once with `bluetoothctl` (`scan on`, `pair <MAC>`,
`trust <MAC>`, `connect <MAC>`) or the desktop's Bluetooth menu.

## Choosing the speaker

What testing on a Pi 4 found:

- **Bluetooth:** clean sound, but a clearly late one: the speaker buffers
  about 100-250 ms, and no Pi setting removes it. Fine for casual playing,
  not for practising timing.
- **Bluetooth speaker's AUX input, from the jack:** hiss even with nothing
  playing, and with the cable unplugged from the Pi. It comes from the
  speaker's AUX input, not the Pi. To keep it down, send a strong signal and
  turn the speaker down: `wpctl set-volume @DEFAULT_AUDIO_SINK@ 1.0`, and
  lower FluidSynth's `-g` only if loud hits crackle.
- **Best for timing:** wired headphones in the jack, powered speakers with
  a line input, or a USB sound card into those.

## Each session

Plug in the Hub, wait about 3 s, and hit a drum. Nothing else to start.

## Low latency (A): what the settings do

| Setting | Why |
|---|---|
| `-z 64 -c 2 -r 48000` | Two buffers of 64 samples: about 2.7 ms of audio buffering. |
| `hw:` device | Goes straight to the card, so no mixer adds buffering. |
| `LimitRTPRIO=95`, `LimitMEMLOCK=infinity` | Lets FluidSynth run its audio thread at real-time priority (it asks for this itself). |
| `-m alsa_seq` + `midi.autoconnect=1` | MIDI arrives through the ALSA sequencer, which FluidSynth links to the Hub. |
| `-is` | No interactive shell (needed under systemd). FluidSynth keeps running as a server instead. |

If you hear clicks or crackles (buffer underruns), use `-z 128` (about 5 ms).
If that is not enough, turn reverb and chorus off with `-R 0 -C 0`.

USB-MIDI from the Hub adds about 1 ms.

## Troubleshooting

| Symptom | Check |
|---|---|
| Service not running | A: `systemctl status timpenny-synth` and `journalctl -u timpenny-synth -e`. B: the same with `--user` after `systemctl` and `journalctl`. |
| Running, no sound from the Hub | `aconnect -l` should list `TimPenny` with a `Connected To:` line to `FLUID Synth`. If not, connect by hand with `aconnect TimPenny 'FLUID Synth'`, or restart the service. If that fixes it, the udev rule isn't firing: `udevadm monitor --udev` while plugging in. |
| `aconnect -l` has no TimPenny; the Hub says "USB MIDI not connected" | Run `lsusb`: Espressif (`303a`) should be listed. If not, the cable is charge-only: use a data cable. |
| "Device or resource busy" | Something else holds the card. On the desktop image this is PipeWire: follow B, or use Lite. |
| B: hand test silent | The output may be muted: `timpenny-audio status`, then `timpenny-audio aux` (it unmutes). |
| Hiss with nothing playing | Unplug the cable at the Pi. Still hissing: it's the speaker's input or the cable, not the Pi (see [Choosing the speaker](#choosing-the-speaker)). |
| Piano instead of timpani | The Program Change was missed. Wait 2 s and hit again: after a pause, the Hub sends it again with the next note. |
| Too quiet or distorted | Change `-g` (0.2 to 1.5) and restart the service. |

## Better-sounding options

- **VSCO 2 Community Edition** timpani (free) is in SFZ format. It plays in
  **sfizz** (`sfizz_jack`), which needs JACK (`jackd -d alsa -p 64 -n 2`) and
  an `aconnect` from TimPenny to sfizz. That means more parts to manage. Its
  Note Off handling also differs: the samples may ring through a damp.
- Any `.sf2` timpani works in FluidSynth. One that only has timpani needs no
  Program Change. If its timpani is not on program 47, set the Hub with
  `prog <n>`.
