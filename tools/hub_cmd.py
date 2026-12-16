#!/usr/bin/env python3
"""Talk to the TimPenny Hub's debug serial port (CDC), and flash it.

    python3 tools/hub_cmd.py stats
    python3 tools/hub_cmd.py "test off"
    python3 tools/hub_cmd.py --listen              # stream the Hub's log
    python3 tools/hub_cmd.py --flash               # bootloader + idf.py flash

The Hub's native USB port runs TinyUSB (MIDI + CDC), so the usual
USB-Serial-JTAG port only exists while the chip is in download mode.
`--flash` sends `bootloader`, waits for that port to appear, then runs
`idf.py -p <port> flash` in receiver/.
"""

from __future__ import annotations

import argparse
import pathlib
import shutil
import subprocess
import sys
import time

import serial
from serial.tools import list_ports

ESPRESSIF_VID = 0x303A
HUB_PID = 0x4009      # esp_tinyusb auto PID: 0x4000 | CDC (bit 0) | MIDI (bit 3)
USJ_PID = 0x1001      # built-in USB-Serial-JTAG (download mode, and the sticks)
ROOT = pathlib.Path(__file__).resolve().parent.parent


def find_all(pid: int) -> set[str]:
    return {p.device for p in list_ports.comports() if p.vid == ESPRESSIF_VID and p.pid == pid}


def find(pid: int) -> str | None:
    ports = sorted(find_all(pid))
    return ports[0] if ports else None


def hub_port() -> str:
    port = find(HUB_PID)
    if not port:
        found = [f"{p.device} ({p.vid:04X}:{p.pid:04X})" for p in list_ports.comports() if p.vid]
        sys.exit(f"Hub not found (USB {ESPRESSIF_VID:04X}:{HUB_PID:04X}). Seen: {found or 'nothing'}")
    return port


def send(port: str, line: str, wait: float = 0.6) -> str:
    with serial.Serial(port, 115200, timeout=0.1) as s:
        s.dtr = True                      # some hosts only deliver CDC data with DTR set
        s.reset_input_buffer()
        s.write(line.encode() + b"\n")
        end, out = time.monotonic() + wait, b""
        while time.monotonic() < end:
            out += s.read(4096)
    return out.decode("utf-8", "replace")


def flash() -> int:
    if not shutil.which("idf.py"):      # check before the Hub is left in download mode
        print("idf.py not found: run  . ~/esp/esp-idf-5.5/export.sh  first")
        return 1
    # A stick also shows up as a USB-Serial-JTAG port, so only trust a port that
    # appears *after* the Hub reboots. Never flash a port that was already there.
    port = hub_port()
    before = find_all(USJ_PID)
    print(f"Hub on {port}: rebooting into download mode")
    try:
        send(port, "bootloader", wait=0.3)
    except serial.SerialException:
        pass                              # the port vanishes as the Hub detaches
    usj = None
    for _ in range(50):
        time.sleep(0.2)
        new = find_all(USJ_PID) - before
        if new:
            usj = sorted(new)[0]
            break
    if not usj:
        print("Download-mode port didn't appear. Hold BOOT while plugging the Hub in, then run\n"
              "  idf.py -p <that port> flash   in receiver/  (check it's not a stick's port).")
        return 1
    print(f"Download mode on {usj}; flashing")
    return subprocess.call(["idf.py", "-p", usj, "flash"], cwd=ROOT / "receiver")


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("command", nargs="?", help="command to send, e.g. stats")
    ap.add_argument("--listen", action="store_true", help="print the Hub's log until Ctrl-C")
    ap.add_argument("--flash", action="store_true", help="reboot to bootloader and flash receiver/")
    args = ap.parse_args()

    if args.flash:
        return flash()
    port = hub_port()
    if args.command:
        try:
            print(send(port, args.command).strip())
        except serial.SerialException:
            print("(Hub disconnected, as expected after reboot/bootloader)")
    if args.listen:
        with serial.Serial(port, 115200, timeout=0.2) as s:
            s.dtr = True
            print(f"Listening on {port} (Ctrl-C to stop)")
            try:
                while True:
                    data = s.read(4096)
                    if data:
                        sys.stdout.write(data.decode("utf-8", "replace"))
                        sys.stdout.flush()
            except KeyboardInterrupt:
                pass
    if not args.command and not args.listen:
        ap.print_help()
    return 0


if __name__ == "__main__":
    sys.exit(main())
