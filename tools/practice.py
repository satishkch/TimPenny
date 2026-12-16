#!/usr/bin/env python3
"""Practice with a metronome: every hit scored early or late, in ms.

    python3 tools/practice.py                       # 80 bpm, 4/4, until Ctrl-C
    python3 tools/practice.py --bpm 100 --bars 8
    python3 tools/practice.py --bpm 60 --sub 2      # score against eighth notes
    python3 tools/practice.py --out captures/practice.csv

Needs the Hub plugged in and FluidSynth running (docs/host-audio-mac.md). The
click is a wood block played by FluidSynth (GM drums, channel 10), so you hear
the click and your timpani through the same audio path, with the same delay.

Timing: a hit reaches this tool as the Hub's Note On, a few ms after the stick
touches the pad; the click you hear leaves the speaker a while after it is
sent. --latency-ms is the sum: the stick-to-sound time from
tools/latency_audio.py (59 ms on MacBook speakers). With it, 0 ms means the
stick touched the pad as you heard the click.

Each hit is matched to the nearest beat (or subdivision, --sub). Negative is
early, positive is late. One bar of count-in is not scored.
"""

from __future__ import annotations

import argparse
import csv
import pathlib
import statistics
import sys
import threading
import time
from dataclasses import dataclass, field

HUB_PORT = "TimPenny"
DRUM_CH = 9  # GM drums, "channel 10"
CLICK_ACCENT, CLICK = 76, 77  # Hi / Low Wood Block
NOTE_NAMES = ["C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"]

GREEN, YELLOW, RED, DIM, RESET = "\033[32m", "\033[33m", "\033[31m", "\033[2m", "\033[0m"


def note_name(n: int) -> str:
    return f"{NOTE_NAMES[n % 12]}{n // 12 - 1}"  # MIDI 60 = C4, 43 = G2


@dataclass
class Hit:
    t: float  # s since the first beat, corrected for latency
    note: int
    velocity: int
    beat: int  # grid index (in subdivisions) it was matched to
    err_ms: float


@dataclass
class Scorer:
    """Matches hit times to a grid of beats. Times are in s from the first beat."""

    bpm: float
    sub: int = 1
    latency_ms: float = 0.0
    skip_beats: int = 0  # count-in: hits matched to these grid points aren't scored
    hits: list[Hit] = field(default_factory=list)

    @property
    def step(self) -> float:
        return 60.0 / self.bpm / self.sub

    def score(self, t_in: float, note: int, velocity: int) -> Hit | None:
        """t_in: Note On arrival, s from the first beat (the first click sent)."""
        t = t_in - self.latency_ms / 1000
        k = round(t / self.step)
        if k < self.skip_beats * self.sub:
            return None
        h = Hit(t, note, velocity, k, (t - k * self.step) * 1000)
        self.hits.append(h)
        return h


def grade(err: float, tight: float, ok: float) -> tuple[str, str]:
    a = abs(err)
    if a <= tight:
        return GREEN, "on time"
    word = "early" if err < 0 else "late"
    return (YELLOW, word) if a <= ok else (RED, word.upper())


def meter(err: float, width: int = 21, span_ms: float = 50) -> str:
    """   early |---------|---------| late, the hit as a dot."""
    half = width // 2
    pos = half + max(-half, min(half, round(err / span_ms * half)))
    cells = ["-"] * width
    cells[half] = "|"
    cells[pos] = "o"
    return "".join(cells)


def summary(s: Scorer, tight: float, ok: float) -> str:
    errs = [h.err_ms for h in s.hits]
    if not errs:
        return "no hits scored"
    n = len(errs)
    sd = statistics.stdev(errs) if n > 1 else 0.0
    early = sum(e < -tight for e in errs)
    late = sum(e > tight for e in errs)
    lines = [
        f"{n} hits | average {statistics.mean(errs):+.1f} ms "
        f"({'you rush' if statistics.mean(errs) < -tight else 'you drag' if statistics.mean(errs) > tight else 'centred'})"
        f" | steadiness (sd) {sd:.1f} ms",
        f"on time (±{tight:.0f} ms) {n - early - late} ({100 * (n - early - late) / n:.0f}%), "
        f"early {early}, late {late}, within ±{ok:.0f} ms {sum(abs(e) <= ok for e in errs)}",
    ]
    notes = sorted({h.note for h in s.hits})
    if len(notes) > 1:
        for nt in notes:
            e = [h.err_ms for h in s.hits if h.note == nt]
            lines.append(f"  {note_name(nt):4s} {len(e):3d} hits, average {statistics.mean(e):+.1f} ms")
    return "\n".join(lines)


def find_port(names: list[str], want: str) -> str | None:
    return next((p for p in names if want.lower() in p.lower()), None)


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--bpm", type=float, default=80)
    ap.add_argument("--beats", type=int, default=4, help="beats per bar (accent on 1); default 4")
    ap.add_argument("--sub", type=int, default=1, choices=(1, 2, 3, 4),
                    help="score against 1 = beats, 2 = eighths, 3 = triplets, 4 = sixteenths")
    ap.add_argument("--bars", type=int, default=0, help="stop after this many bars (0: until Ctrl-C)")
    ap.add_argument("--latency-ms", type=float, default=59, help="stick-to-sound time (default 59, MacBook speakers)")
    ap.add_argument("--tight", type=float, default=15, help="'on time' within this many ms (default 15)")
    ap.add_argument("--ok", type=float, default=35, help="yellow within this many ms, red beyond (default 35)")
    ap.add_argument("--volume", type=int, default=100, help="click velocity 1-127")
    ap.add_argument("--out", type=pathlib.Path, help="save every hit to a CSV")
    args = ap.parse_args()

    import mido

    hub = find_port(mido.get_input_names(), HUB_PORT)
    synth = find_port(mido.get_output_names(), "fluid")
    if not hub:
        sys.exit(f"no MIDI input named {HUB_PORT}: is the Hub plugged in?")
    if not synth:
        sys.exit("no FluidSynth MIDI port: start FluidSynth (docs/host-audio-mac.md)")

    sc = Scorer(args.bpm, args.sub, args.latency_ms, skip_beats=args.beats)
    beat_s = 60.0 / args.bpm
    start: list[float] = []
    lock = threading.Lock()

    def on_midi(msg):
        if msg.type != "note_on" or msg.velocity == 0 or not start:
            return
        t_in = time.perf_counter() - start[0]
        with lock:
            h = sc.score(t_in, msg.note, msg.velocity)
        if h is None:
            return
        col, word = grade(h.err_ms, args.tight, args.ok)
        bar, rest = divmod(h.beat, args.beats * args.sub)
        pos = f"{bar:3d}.{rest // args.sub + 1}" + (f"+{rest % args.sub}" if args.sub > 1 and rest % args.sub else "  ")
        print(f"{pos}  {note_name(h.note):4s} v{h.velocity:<3d} {col}{h.err_ms:+6.1f} ms  "
              f"early {meter(h.err_ms)} late  {word}{RESET}", flush=True)

    print(f"{args.bpm:g} bpm, {args.beats}/4, scoring {['', 'beats', 'eighths', 'triplets', 'sixteenths'][args.sub]}, "
          f"latency {args.latency_ms:g} ms. One bar of count-in; Ctrl-C to stop.")
    total_beats = (args.bars + 1) * args.beats if args.bars else None
    with mido.open_output(synth) as out, mido.open_input(hub, callback=on_midi):
        try:
            t0 = time.perf_counter() + 0.5
            start.append(t0)
            k = 0
            while total_beats is None or k < total_beats:
                due = t0 + k * beat_s
                while (left := due - time.perf_counter()) > 0.002:
                    time.sleep(left - 0.002)
                while time.perf_counter() < due:
                    pass
                accent = k % args.beats == 0
                out.send(mido.Message("note_on", channel=DRUM_CH, note=CLICK_ACCENT if accent else CLICK,
                                      velocity=args.volume))
                if k < args.beats:
                    print(f"{DIM}count-in {k + 1}{RESET}", flush=True)
                elif accent:
                    print(f"{DIM}--- bar {k // args.beats} ---{RESET}", flush=True)
                k += 1
            time.sleep(beat_s)  # let the last beat's hits arrive
        except KeyboardInterrupt:
            pass
    print()
    with lock:
        print(summary(sc, args.tight, args.ok))
        if args.out:
            args.out.parent.mkdir(parents=True, exist_ok=True)
            with open(args.out, "w", newline="") as f:
                w = csv.writer(f)
                w.writerow(["t_s", "bar_beat_index", "note", "velocity", "err_ms"])
                for h in sc.hits:
                    w.writerow([f"{h.t:.4f}", h.beat, h.note, h.velocity, f"{h.err_ms:.1f}"])
            print(f"saved {args.out}")


if __name__ == "__main__":
    main()
