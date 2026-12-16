#!/usr/bin/env python3
"""End-to-end latency by ear: one microphone hears the stick hit the pad, then the synth.

    python3 tools/latency_audio.py record                 # 30 s, then analyse
    python3 tools/latency_audio.py record --seconds 60 --out captures/latency_penny.wav
    python3 tools/latency_audio.py analyze captures/latency_penny.wav [--plot]
    python3 tools/latency_audio.py devices                # list microphones

Set up: the synth playing (FluidSynth on the Mac, docs/host-audio-mac.md), and
the pad and the speaker about the same distance from the mic (each 30 cm of
extra distance adds ~0.9 ms). Single strokes, about one a second.

While recording, the tool also listens to the Hub's MIDI (CoreMIDI lets
FluidSynth and this tool both read it) and notes when each Note On arrives.
That only tells it where to look: the Mac's MIDI timestamps and the mic's
clock disagree by ~20 ms (CoreAudio misreports the mic's latency), so the
gap is measured between the two sounds alone, on the one mic:

  stick -> sound  the stick on the pad to the timpani from the speaker: hit
                  detection, radio, Hub, USB, CoreMIDI, FluidSynth, CoreAudio,
                  the speaker

Onsets: the synth is the rise of the 1-12 kHz band (the timpani mallet's
attack; laptop speakers have little bass) up to 250 ms after the Note On,
smoothed over 3 ms; the stick is the rise of the whole band (40 Hz-12 kHz)
from 60 ms before the Note On to 8 ms before the synth. Each onset is where
the band, walking back from its peak, stays under 5% (synth) or 10% (stick)
of the rise for 4 ms. The WAV and a .midi.csv with the Note On times are
kept in captures/.
"""

from __future__ import annotations

import argparse
import csv
import pathlib
import statistics
import sys
import time
import wave

import numpy as np

FS = 48000
STICK_BAND = (40, 12000)
SYNTH_BAND = (1000, 12000)
HUB_PORT = "TimPenny"


def band_envelope(x: np.ndarray, lo: float, hi: float, fs: int) -> np.ndarray:
    """Envelope of x within [lo, hi] Hz: analytic signal by FFT, zero phase (no lag)."""
    n = len(x)
    nfft = 1 << (n - 1).bit_length()
    spec = np.fft.fft(x, nfft)
    f = np.fft.fftfreq(nfft, 1 / fs)
    keep = (f >= lo) & (f <= hi)  # positive band only, doubled: analytic signal
    spec = np.where(keep, 2 * spec, 0)
    env = np.abs(np.fft.ifft(spec)[:n])
    k = max(1, int(fs * 0.0005))  # 0.5 ms smoothing
    return np.convolve(env, np.ones(k) / k, mode="same")


def read_wav(path: pathlib.Path) -> tuple[np.ndarray, int]:
    with wave.open(str(path), "rb") as w:
        fs, ch, sw = w.getframerate(), w.getnchannels(), w.getsampwidth()
        raw = w.readframes(w.getnframes())
    if sw != 2:
        sys.exit(f"{path}: only 16-bit WAV is supported")
    x = np.frombuffer(raw, dtype="<i2").astype(np.float64) / 32768
    return x.reshape(-1, ch)[:, 0], fs


def write_wav(path: pathlib.Path, x: np.ndarray, fs: int) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    pcm = (np.clip(x, -1, 1) * 32767).astype("<i2")
    with wave.open(str(path), "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(fs)
        w.writeframes(pcm.tobytes())


def midi_path(wav: pathlib.Path) -> pathlib.Path:
    return wav.with_suffix(".midi.csv")


def onset(env: np.ndarray, lo: int, hi: int, base: float, fs: int, frac: float) -> tuple[int | None, float]:
    """Onset of the biggest rise in env[lo:hi] over base; (None, rise) if it runs into lo.

    Walks back from the peak to the last stretch of >= 4 ms under frac of the rise:
    a single sample under the line (sounds dip in their first ms) is not the onset.
    """
    pk = lo + int(np.argmax(env[lo:hi]))
    rise = env[pk] - base
    level = base + frac * rise
    run, below = int(0.004 * fs), 0
    for j in range(pk, lo, -1):
        below = below + 1 if env[j] <= level else 0
        if below >= run:
            return j + run, rise
    return None, rise


def analyse(x: np.ndarray, fs: int, notes: list[float], args) -> list[dict]:
    stick = band_envelope(x, *STICK_BAND, fs)
    synth = band_envelope(x, *SYNTH_BAND, fs)
    # The timpani's attack builds over 20-30 ms in sharp spikes: smooth it (3 ms)
    # and take 5% of the rise, or the onset jumps between spikes.
    k = int(0.003 * fs)
    synth = np.convolve(synth, np.ones(k) / k, mode="same")
    ms = lambda v: int(v / 1000 * fs)  # noqa: E731
    hits = []
    for tn in notes:
        m = int(tn * fs)
        if m - ms(400) < 0 or m + ms(args.max_ms) > len(x):
            continue
        h = {"t": tn, "stick_x": 0.0}
        # Background: the quiet part of the 0.4 s before the hit
        base_s = np.percentile(stick[m - ms(400) : m - ms(80)], 20)
        base_y = np.percentile(synth[m - ms(400) : m - ms(80)], 20)
        y_on, y_rise = onset(synth, m, m + ms(args.max_ms), base_y, fs, 0.05)
        h["synth_x"] = (y_rise + base_y) / (base_y + 1e-9)
        if y_on is None or h["synth_x"] < args.min_ratio:
            h["why"] = "synth not heard"
            hits.append(h)
            continue
        h["synth_t"] = y_on / fs
        lo, hi = m - ms(args.stick_ms), y_on - ms(8)
        s_on, s_rise = onset(stick, lo, hi, base_s, fs, 0.10) if hi - lo > ms(10) else (None, 0.0)
        h["stick_x"] = (s_rise + base_s) / (base_s + 1e-9)
        if s_on is None or h["stick_x"] < args.min_ratio:
            h["why"] = "stick not heard before the synth"
        else:
            h["stick_t"] = s_on / fs
            h["lat_ms"] = (y_on - s_on) / fs * 1000
        hits.append(h)
    if args.plot:
        plot(x, fs, stick, synth, hits)
    return hits


def report(hits: list[dict]) -> None:
    print(f"{'#':>3} {'time s':>7} {'stick->sound ms':>16} {'stick':>6} {'synth':>6}")
    for n, h in enumerate(hits, 1):
        lat = f"{h['lat_ms']:.1f}" if "lat_ms" in h else "-"
        note = f"  ({h['why']})" if "why" in h else ""
        print(f"{n:3d} {h['t']:7.2f} {lat:>16} {h['stick_x']:5.0f}x {h['synth_x']:5.0f}x{note}")
    v = [h["lat_ms"] for h in hits if "lat_ms" in h]
    print(f"\n{len(hits)} MIDI notes, {len(v)} with both sounds")
    if v:
        sd = statistics.stdev(v) if len(v) > 1 else 0.0
        print(f"stick -> sound: median {statistics.median(v):.1f} ms, mean {statistics.mean(v):.1f}, "
              f"sd {sd:.1f}, min {min(v):.1f}, max {max(v):.1f}")
    print("(stick / synth: loudness over the background; under ~5x is near the noise)")


def plot(x, fs, stick, synth, hits) -> None:
    import matplotlib.pyplot as plt

    t = np.arange(len(x)) / fs
    fig, ax = plt.subplots(3, 1, sharex=True, figsize=(12, 7))
    ax[0].plot(t, x, lw=0.4)
    ax[0].set_ylabel("mic")
    ax[1].plot(t, stick, lw=0.5, color="tab:orange")
    ax[1].set_ylabel("40 Hz-12 kHz (stick)")
    ax[2].plot(t, synth, lw=0.5, color="tab:green")
    ax[2].set_ylabel("1-12 kHz (synth)")
    for h in hits:
        for a in ax:
            a.axvline(h["t"], color="k", lw=0.6, ls=":")
            if "stick_t" in h:
                a.axvline(h["stick_t"], color="tab:red", lw=0.6)
            if "synth_t" in h:
                a.axvline(h["synth_t"], color="tab:blue", lw=0.6)
    ax[2].set_xlabel("s  (red: stick, dotted: Note On as the Mac saw it, blue: synth)")
    plt.tight_layout()
    plt.show()


def record(args) -> pathlib.Path:
    import mido
    import sounddevice as sd

    ports = [p for p in mido.get_input_names() if p.startswith(HUB_PORT)]
    if not ports:
        sys.exit(f"no MIDI input named {HUB_PORT}: is the Hub plugged in?")
    out = pathlib.Path(args.out or time.strftime("captures/latency_%Y%m%d_%H%M%S.wav"))
    chunks: list[np.ndarray] = []
    t0: list[float] = []
    notes: list[tuple[float, int, int]] = []
    stream: list = []

    def on_audio(indata, frames, ti, status):
        if not t0:
            t0.append(ti.inputBufferAdcTime)
        chunks.append(indata[:, 0].copy())

    def on_midi(msg):
        if msg.type == "note_on" and msg.velocity > 0 and stream and t0:
            notes.append((stream[0].time - t0[0], msg.note, msg.velocity))

    name = sd.query_devices(args.device, "input")["name"]
    print(f"recording {args.seconds:.0f} s from {name}, MIDI from {ports[0]}: "
          "hit the pad about once a second ...")
    with sd.InputStream(samplerate=FS, channels=1, dtype="float32", device=args.device,
                        blocksize=256, callback=on_audio) as st, mido.open_input(ports[0], callback=on_midi):
        stream.append(st)
        time.sleep(args.seconds)
    x = np.concatenate(chunks).astype(np.float64)
    write_wav(out, x, FS)
    with open(midi_path(out), "w", newline="") as f:
        w = csv.writer(f)
        w.writerow(["t_s", "note", "velocity"])
        w.writerows((f"{t:.6f}", n, v) for t, n, v in notes)
    print(f"saved {out} and {midi_path(out).name}: {len(notes)} MIDI notes, peak {np.abs(x).max():.2f} of full scale")
    if np.abs(x).max() > 0.99:
        print("warning: clipped; move the mic away or lower the volume")
    return out


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    r = sub.add_parser("record", help="record mic + Hub MIDI, save, analyse")
    r.add_argument("--seconds", type=float, default=30)
    r.add_argument("--out", help="WAV path (default captures/latency_<time>.wav)")
    r.add_argument("--device", type=int, help="input device number (see 'devices')")
    a = sub.add_parser("analyze", help="analyse a saved WAV (with its .midi.csv)")
    a.add_argument("wav", type=pathlib.Path)
    sub.add_parser("devices", help="list audio devices")
    for p in (r, a):
        p.add_argument("--plot", action="store_true", help="show the bands and what was found")
        p.add_argument("--stick-ms", type=float, default=60, help="search the stick from this far before the Note On (default 60)")
        p.add_argument("--max-ms", type=float, default=250, help="search the synth up to this far after the Note On (default 250)")
        p.add_argument("--min-ratio", type=float, default=5, help="a sound must be this x the background")
    args = ap.parse_args()

    if args.cmd == "devices":
        import sounddevice as sd

        print(sd.query_devices())
        return
    path = record(args) if args.cmd == "record" else args.wav
    if not midi_path(path).exists():
        sys.exit(f"{midi_path(path)} not found: record with this version of the tool")
    with open(midi_path(path)) as f:
        notes = [float(row["t_s"]) for row in csv.DictReader(f)]
    x, fs = read_wav(path)
    report(analyse(x, fs, notes, args))


if __name__ == "__main__":
    main()
