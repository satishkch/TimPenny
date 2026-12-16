#!/usr/bin/env python3
"""Send one command to a stick over USB and print its reply.

    python3 tools/stick_cmd.py det mode 1          # air mode (until the stick restarts)
    python3 tools/stick_cmd.py det mode 0          # back to pad mode
    python3 tools/stick_cmd.py --port /dev/cu.usbmodemXXXX screen blink 20
    python3 tools/stick_cmd.py help

The stick is found like log_imu.py finds it (the Hub's port is never used);
pass --port when two sticks are plugged in.
"""

from __future__ import annotations

import argparse
import sys
import time

import serial

from tp_stream import find_port


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--port", help="serial port (default: the only stick on USB)")
    ap.add_argument("--wait", type=float, default=0.8, help="seconds to collect the reply")
    ap.add_argument("command", nargs="+", help="stick command and arguments, e.g. det mode 1")
    args = ap.parse_args()

    port = args.port or find_port()
    with serial.Serial(port, 115200, timeout=0.1) as s:
        s.write(b"stop\r\n")                 # in case a capture left the stream running
        time.sleep(0.2)
        s.reset_input_buffer()
        s.write((" ".join(args.command) + "\r\n").encode())
        s.flush()
        end = time.monotonic() + args.wait
        out = b""
        while time.monotonic() < end:
            out += s.read(4096)
    text = out.decode(errors="replace")
    # Drop live hit lines and binary noise; keep what answers the command.
    lines = [ln for ln in text.splitlines() if ln.strip() and not ln.startswith("hit drum")]
    print(f"{port}: " + "\n".join(lines) if lines else f"{port}: (no reply)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
