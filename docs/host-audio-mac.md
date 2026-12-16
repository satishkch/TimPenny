# Hearing timpani on a Mac

The Hub is a USB-MIDI device called **TimPenny**. It sends on **channel 1**:

- **GM Program Change 47 (Timpani)** before the first note, and again after 2 s of silence
- **Note On** for each hit, at the drum's pitch (default G2, C3, D3, E3 = MIDI 43, 48, 50, 52)
- **Note Off** when a damp gesture is made

GarageBand ignores Program Change, so it plays whatever instrument the track has, and it
has no good timpani of its own. FluidSynth with a General MIDI SoundFont follows the
Program Change and switches to timpani on its own. It also honors Note Off, so damping can
be heard.

## One-time setup

1. Install FluidSynth:

   ```bash
   brew install fluid-synth
   ```

   If Homebrew says Xcode or the Command Line Tools are too outdated (this happens after a
   macOS upgrade), update the tools and run the install again:

   ```bash
   softwareupdate --list
   sudo softwareupdate --install "Command Line Tools for Xcode <version>"
   ```

2. Download the free **GeneralUser GS** SoundFont (schristiancollins.com/generaluser.php or
   github.com/mrbumpy409/GeneralUser-GS), unzip it, and keep the `.sf2` file:

   ```bash
   mkdir -p ~/SoundFonts && mv ~/Downloads/GeneralUser*/*.sf2 ~/SoundFonts/
   ```

## Each session

1. Plug in the Hub **first**.
2. Start FluidSynth with MIDI autoconnect on:

   ```bash
   fluidsynth -a coreaudio -m coremidi -o midi.autoconnect=1 ~/SoundFonts/GeneralUser-GS.sf2
   ```

3. Hit a drum. You should hear timpani. Type `quit` at the `>` prompt to stop.

Without `-o midi.autoconnect=1`, FluidSynth opens its own MIDI input but does not connect
to the Hub. Autoconnect only links devices present at startup, so **restart FluidSynth
after the Hub is unplugged, reset or reflashed.**

Quiet? Add `-g 1.0` (FluidSynth's default gain is 0.2).

## Latency

Measured with `tools/latency_audio.py` ([commands.md](commands.md#latency-test)): about **59 ms**
from the stick on the pad to the timpani from the MacBook speakers. TimPenny's part is
~5 ms; the rest is the Mac's audio path. FluidSynth's buffer settings (`-z`, `-c`) don't
change it, and the smallest ones make it go silent. Wired headphones or a USB audio
interface may be faster; not measured yet.

## Troubleshooting

| Symptom | Check |
|---|---|
| No sound at all | At the `>` prompt, `noteon 0 48 100` should play. If not, check the Mac's audio output. |
| Prompt plays, Hub doesn't | Was the Hub plugged in before FluidSynth started? Restart FluidSynth. Audio MIDI Setup → Window → Show MIDI Studio should show TimPenny, not greyed out. |
| Piano instead of timpani | The Program Change was missed. Wait 2 s and hit again; the Hub resends it after an idle gap. |
| Damp doesn't cut the ring | The patch ignores Note Off (many sampled timpani do). GeneralUser GS honors it. |

## Better-sounding options

For a more realistic sound, load a sampled orchestral timpani as an Audio Unit on a GarageBand
(or Logic) Software Instrument track. You pick the instrument by hand there, because
GarageBand ignores Program Change:

- **BBC Symphony Orchestra Discover** (Spitfire Audio, free)
- **VSCO 2 Community Edition** samples in the free **sforzando** player
- **Decent Sampler** with a free timpani library
