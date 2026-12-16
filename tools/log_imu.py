#!/usr/bin/env python3
"""Capture the raw IMU stream from a TimPenny stick to CSV.

    python3 tools/log_imu.py                      # until Ctrl-C
    python3 tools/log_imu.py --seconds 30 -o captures/pad_rolls.csv
    python3 tools/log_imu.py --det mode=1 -o captures/air_single.csv   # air mode while recording

Writes <out>.csv (one row per sample, scaled to g and deg/s),
<out>_markers.csv (on-stick hit detections and BOOT-button presses) and
<out>_hits.csv (each detected hit: drum, velocity, swing speed, angles).
Press the BOOT button on the stick to drop a marker, e.g. "next: soft strokes".
"""

from __future__ import annotations

import argparse
import csv
import datetime as dt
import pathlib
import sys
import time

import serial

from tp_stream import (MARK_NAMES, FrameParser, Hit, Info, Marker, Sample, Stats,
                       Text, Unwrapper, find_port)

HIT_COLUMNS = ["t_s", "t_us", "drum", "velocity", "swing_dps", "impact_mg",
               "roll_deg", "pitch_deg", "yaw_deg", "since_last_ms"]


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--port", help="serial port (default: first /dev/cu.usbmodem*)")
    ap.add_argument("-o", "--out", help="output CSV (default: captures/imu_<time>.csv)")
    ap.add_argument("--seconds", type=float, help="stop after this long")
    ap.add_argument("--quiet", action="store_true", help="don't print device log lines")
    ap.add_argument("--det", action="append", default=[], metavar="NAME=VALUE",
                    help="set a detector setting on the stick first (lost at reset); saved in the "
                         "capture so replay.py uses it too")
    args = ap.parse_args()
    det = []
    for it in args.det:
        k, _, v = it.partition("=")
        if not v:
            raise SystemExit(f"--det needs name=value, got {it!r}")
        det.append((k.strip(), int(v)))

    port = args.port or find_port()
    out = pathlib.Path(args.out or f"captures/imu_{dt.datetime.now():%Y%m%d_%H%M%S}.csv")
    out.parent.mkdir(parents=True, exist_ok=True)
    mark_path = out.with_name(out.stem + "_markers.csv")
    hit_path = out.with_name(out.stem + "_hits.csv")

    ser = serial.Serial(port, 115200, timeout=0.1)
    ser.reset_input_buffer()
    ser.write(b"stop\n")
    for k, v in det:
        ser.write(f"det {k} {v}\n".encode())
        time.sleep(0.05)
    ser.write(b"bin\n")

    parser = FrameParser()
    t_unwrap, ts_unwrap = Unwrapper(32), Unwrapper(24)
    info: Info | None = None
    t0 = None
    n_samples = n_markers = n_hits = 0
    started = time.monotonic()

    with out.open("w", newline="") as f_s, mark_path.open("w", newline="") as f_m, \
            hit_path.open("w", newline="") as f_h:
        ws, wm, wh = csv.writer(f_s), csv.writer(f_m), csv.writer(f_h)
        wm.writerow(["t_s", "t_us", "kind", "value"])
        wh.writerow(HIT_COLUMNS)
        header_written = False
        try:
            while args.seconds is None or time.monotonic() - started < args.seconds:
                for fr in parser.feed(ser.read(4096)):
                    if isinstance(fr, Info):
                        if info is None:
                            print(f"{fr.name} fw {fr.fw}: ODR {fr.odr_hz} Hz, poll {fr.poll_us} us, "
                                  f"hit thr {fr.hit_thr_mg} mg -> {out}")
                        info = fr
                    elif isinstance(fr, Sample):
                        if info is None:
                            continue          # need the scaling first; INFO follows 'bin' at once
                        if not header_written:
                            f_s.write(f"# name={info.name} fw={info.fw} odr_hz={info.odr_hz} "
                                      f"poll_us={info.poll_us} hit_thr_mg={info.hit_thr_mg} "
                                      f"refractory_ms={info.refractory_ms}"
                                      + "".join(f" det_{k}={v}" for k, v in det) + "\n")
                            ws.writerow(["t_s", "t_us", "imu_ts", "ax_g", "ay_g", "az_g",
                                         "gx_dps", "gy_dps", "gz_dps"])
                            header_written = True
                        t = t_unwrap(fr.t_us)
                        t0 = t if t0 is None else t0
                        a, g = info.acc_lsb_per_g, info.gyr_lsb_per_dps
                        ws.writerow([f"{(t - t0) / 1e6:.6f}", t, ts_unwrap(fr.imu_ts),
                                     *(f"{v / a:.4f}" for v in fr.acc),
                                     *(f"{v / g:.2f}" for v in fr.gyr)])
                        n_samples += 1
                    elif isinstance(fr, Marker):
                        t = t_unwrap(fr.t_us)
                        rel = (t - t0) / 1e6 if t0 is not None else 0.0
                        wm.writerow([f"{rel:.6f}", t, MARK_NAMES.get(fr.kind, fr.kind), fr.value])
                        n_markers += 1
                        if fr.kind != 1:          # hits are printed from their HIT frame
                            print(f"\n  {rel:8.3f} s  BOOT marker")
                    elif isinstance(fr, Hit):
                        t = t_unwrap(fr.t_us)
                        rel = (t - t0) / 1e6 if t0 is not None else 0.0
                        wh.writerow([f"{rel:.6f}", t, fr.drum, fr.velocity, fr.swing_dps, fr.impact_mg,
                                     fr.roll_deg, fr.pitch_deg, fr.yaw_deg, fr.since_last_ms])
                        n_hits += 1
                        print(f"\n  {rel:8.3f} s  hit drum {fr.drum} vel {fr.velocity:3d} | swing {fr.swing_dps:4d} dps "
                              f"| roll {fr.roll_deg:6.1f} pitch {fr.pitch_deg:6.1f}", end="")
                    elif isinstance(fr, Stats):
                        print(f"\r{n_samples} samples, {n_markers} markers | gaps {fr.gaps}, "
                              f"i2c err {fr.i2c_errors}, drops {fr.stream_drops}, "
                              f"max read {fr.max_read_us} us, glitches {fr.ts_glitches}, crc err {parser.crc_errors}   ",
                              end="", flush=True)
                    elif isinstance(fr, Text) and not args.quiet:
                        print(f"\n[stick] {fr.text}")
        except KeyboardInterrupt:
            pass
        except serial.SerialException as e:
            print(f"\nPort closed ({e}); the stick was unplugged or reset. Keeping what was captured.")
        finally:
            try:
                ser.write(b"stop\n")
                ser.flush()                    # send it before the port closes
                time.sleep(0.1)
            except serial.SerialException:
                pass
            ser.close()

    print(f"\nSaved {n_samples} samples to {out}, {n_markers} markers and {n_hits} hits "
          f"(..._markers.csv, ..._hits.csv)")
    if info is None:
        print("No INFO frame received: is the stick running the TimPenny firmware?", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
