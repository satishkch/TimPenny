#!/usr/bin/env python3
"""Print MIDI from the TimPenny Hub with host timestamps.

    pip3 install mido python-rtmidi
    python3 tools/midi_monitor.py            # first input whose name contains "TimPenny"
    python3 tools/midi_monitor.py --list
    python3 tools/midi_monitor.py --port "Some Other Device"

Each line: host time, gap since the previous Note On, message. On exit it
summarises the Note On intervals, which for the Hub's test notes (`test on`) should be
1000 ms with a few ms of jitter.
"""

from __future__ import annotations

import argparse
import statistics
import sys
import time

try:
    import mido
except ImportError:
    sys.exit("Needs mido + python-rtmidi:  pip3 install mido python-rtmidi")

NOTE_NAMES = ["C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"]


def note_name(n: int) -> str:
    return f"{NOTE_NAMES[n % 12]}{n // 12 - 1}"   # MIDI 60 = C4, 43 = G2


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--port", help="input name (substring match), default 'TimPenny'")
    ap.add_argument("--list", action="store_true", help="list MIDI inputs and exit")
    args = ap.parse_args()

    names = mido.get_input_names()
    if args.list:
        print("\n".join(names) or "(no MIDI inputs)")
        return 0
    want = args.port or "TimPenny"
    matches = [n for n in names if want.lower() in n.lower()]
    if not matches:
        print(f"No MIDI input matching '{want}'. Inputs: {names or 'none'}")
        return 1

    print(f"Listening on '{matches[0]}' (Ctrl-C to stop)")
    t0 = time.perf_counter()
    last_on = None
    intervals = []
    with mido.open_input(matches[0]) as port:
        try:
            for msg in port:
                now = time.perf_counter()
                t_ms = (now - t0) * 1000
                if msg.type == "note_on" and msg.velocity > 0:
                    gap = ""
                    if last_on is not None:
                        intervals.append((now - last_on) * 1000)
                        gap = f"+{intervals[-1]:7.1f} ms"
                    last_on = now
                    print(f"{t_ms:10.1f} ms {gap:>12}  NOTE ON  {note_name(msg.note):4} ({msg.note:3}) "
                          f"vel {msg.velocity:3}  ch {msg.channel + 1}")
                elif msg.type in ("note_off", "note_on"):
                    print(f"{t_ms:10.1f} ms {'':>12}  note off {note_name(msg.note):4} ({msg.note:3})  "
                          f"ch {msg.channel + 1}")
                else:
                    print(f"{t_ms:10.1f} ms {'':>12}  {msg}")
        except KeyboardInterrupt:
            pass

    if len(intervals) >= 2:
        print(f"\n{len(intervals) + 1} Note Ons. Interval: mean {statistics.mean(intervals):.1f} ms, "
              f"stdev {statistics.stdev(intervals):.1f} ms, min {min(intervals):.1f}, max {max(intervals):.1f}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
