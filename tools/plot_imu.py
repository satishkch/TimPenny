#!/usr/bin/env python3
"""Plot a capture from log_imu.py with hit and button markers.

    python3 tools/plot_imu.py captures/imu_20261202_180000.csv
    python3 tools/plot_imu.py capture.csv --start 4 --end 6 --save rolls.png

Panels: acceleration (x, y, z), gyro (x, y, z) and the hit detector's input,
| |a| - 1 g |, with its threshold. Red lines are on-stick hit detections,
green lines are BOOT-button markers.
"""

from __future__ import annotations

import argparse
import csv
import pathlib
import re

import matplotlib.pyplot as plt
import numpy as np


def read_capture(path: pathlib.Path):
    meta = {}
    with path.open() as f:
        first = f.readline()
    for k, v in re.findall(r"(\w+)=(.*?)(?=\s+\w+=|\s*$)", first if first.startswith("#") else ""):
        meta[k] = v
    skip = 1 if first.startswith("#") else 0   # metadata line written by log_imu.py
    data = np.genfromtxt(path, delimiter=",", names=True, skip_header=skip)
    marks = []
    mpath = path.with_name(path.stem + "_markers.csv")
    if mpath.exists():
        with mpath.open() as f:
            marks = [(float(r["t_s"]), r["kind"], int(r["value"])) for r in csv.DictReader(f)]
    return data, marks, meta


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("csv", type=pathlib.Path)
    ap.add_argument("--start", type=float, help="seconds")
    ap.add_argument("--end", type=float, help="seconds")
    ap.add_argument("--save", type=pathlib.Path, help="write a PNG instead of opening a window")
    args = ap.parse_args()

    d, marks, meta = read_capture(args.csv)
    t = d["t_s"]
    sel = np.ones_like(t, dtype=bool)
    if args.start is not None:
        sel &= t >= args.start
    if args.end is not None:
        sel &= t <= args.end
    t = t[sel]
    marks = [m for m in marks if (args.start is None or m[0] >= args.start)
             and (args.end is None or m[0] <= args.end)]

    acc = np.vstack([d["ax_g"], d["ay_g"], d["az_g"]])[:, sel]
    gyr = np.vstack([d["gx_dps"], d["gy_dps"], d["gz_dps"]])[:, sel]
    dev = np.abs(np.linalg.norm(acc, axis=0) - 1.0)

    fig, ax = plt.subplots(3, 1, sharex=True, figsize=(13, 8))
    title = meta.get("name", args.csv.name)
    if "odr_hz" in meta:
        title += f" | {meta['odr_hz']} Hz"
    if len(t) > 1:
        dt_ms = np.diff(t) * 1000
        title += f" | {len(t)} samples, median dt {np.median(dt_ms):.3f} ms, max dt {dt_ms.max():.2f} ms"
    fig.suptitle(title)

    for i, lab in enumerate("xyz"):
        ax[0].plot(t, acc[i], lw=0.8, label=f"a{lab}")
        ax[1].plot(t, gyr[i], lw=0.8, label=f"g{lab}")
    ax[0].set_ylabel("accel (g)")
    ax[0].axhline(16, color="grey", ls=":", lw=0.8)
    ax[0].axhline(-16, color="grey", ls=":", lw=0.8)
    ax[1].set_ylabel("gyro (deg/s)")
    ax[2].plot(t, dev, lw=0.8, color="black", label="| |a| - 1 g |")
    if "hit_thr_mg" in meta:
        ax[2].axhline(float(meta["hit_thr_mg"]) / 1000, color="red", ls="--", lw=0.8, label="hit threshold")
    ax[2].set_ylabel("deviation (g)")
    ax[2].set_xlabel("time (s)")

    for tm, kind, value in marks:
        color = "red" if kind == "hit" else "green"
        for a in ax:
            a.axvline(tm, color=color, lw=0.7, alpha=0.6)
    for a in ax:
        a.legend(loc="upper right", fontsize=8)
        a.grid(alpha=0.3)
    fig.tight_layout()

    if args.save:
        fig.savefig(args.save, dpi=120)
        print(f"wrote {args.save}")
    else:
        plt.show()


if __name__ == "__main__":
    main()
