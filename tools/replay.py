#!/usr/bin/env python3
"""Replay a capture through the stick's hit detector (the same C code), to tune it.

    python3 tools/replay.py captures/pad_single.csv
    python3 tools/replay.py captures/pad_rolls.csv --set impact_mg=2500 --set refractory_ms=25
    python3 tools/replay.py captures/drum_switch.csv --plot
    python3 tools/replay.py captures/pad_single.csv --axes     # which IMU axis is the stick?

Prints every hit (time, drum, velocity, swing speed, impact, angles, gap since
the previous one) and a summary. BOOT markers from the capture are listed in
time order with the hits, so you can line up "these were soft strokes".
Settings are the stick's `det` names; once they work here, set the same on the
stick with `det <name> <value>`.
"""

from __future__ import annotations

import argparse
import csv
import pathlib
import statistics
import sys

import numpy as np

sys.path.insert(0, str(pathlib.Path(__file__).parent))
from plot_imu import read_capture  # noqa: E402
from tp_det import ANGLE_NAMES, EV_CALIBRATED, Detector, config_names  # noqa: E402

ACC_LSB, GYR_LSB = 2048, 16


def parse_settings(items: list[str]) -> dict[str, int]:
    out = {}
    for it in items:
        k, _, v = it.partition("=")
        if not v:
            raise SystemExit(f"--set needs name=value, got {it!r}")
        out[k.strip()] = int(v)
    return out


def axes_report(d, odr: float) -> None:
    acc = np.stack([d["ax_g"], d["ay_g"], d["az_g"]], axis=1)
    gyr = np.stack([d["gx_dps"], d["gy_dps"], d["gz_dps"]], axis=1)
    # Motion-only acceleration: subtract gravity using the detector's "up".
    det = Detector(odr)
    up = np.zeros_like(acc)
    ar = np.rint(acc * ACC_LSB).astype(int)
    gr = np.rint(gyr * GYR_LSB).astype(int)
    for i in range(len(acc)):
        det.feed(ar[i].tolist(), gr[i].tolist(), int(d["t_us"][i]))
        up[i] = det.up()
    dyn = acc - up
    wn = np.linalg.norm(gyr, axis=1)
    an = np.linalg.norm(acc, axis=1)
    swing = (wn > 300) & (an < 6)          # swinging, not the impact itself
    still = (wn < 10) & (np.abs(an - 1) < 0.05)
    print(f"swing samples (|gyro| > 300 dps, |a| < 6 g): {swing.sum()}, still samples: {still.sum()}")
    if still.sum():
        g = acc[still].mean(axis=0)
        print(f"  at rest, gravity reads  x {g[0]:+.2f}  y {g[1]:+.2f}  z {g[2]:+.2f} g")
    if swing.sum() < 50:
        print("  not enough swinging in this capture to say which axis is the stick")
        return
    mw = np.abs(gyr[swing]).mean(axis=0)
    ma = dyn[swing].mean(axis=0)
    print(f"  mean |gyro| while swinging: x {mw[0]:6.0f}  y {mw[1]:6.0f}  z {mw[2]:6.0f} dps")
    print(f"  mean accel minus gravity:   x {ma[0]:+6.2f}  y {ma[1]:+6.2f}  z {ma[2]:+6.2f} g")
    rot = int(np.argmax(mw))
    others = [i for i in range(3) if i != rot]
    k = max(others, key=lambda i: abs(ma[i]))
    sign = -1 if ma[k] > 0 else 1          # centripetal force points from the tip to the wrist
    print(f"  swing turns mostly about {'xyz'[rot]}; the swing pulls along {'xyz'[k]}")
    print(f"  guess: long_axis = {sign * (k + 1)}  ({'+' if sign > 0 else '-'}{'xyz'[k]} points to the tip). "
          "Check it: with the stick tip up, `angles` should show pitch near +90.")


def starts_still(acc, gyr, odr: float) -> bool:
    """Does the capture have a still second in its first 3 s (so the detector calibrates)?"""
    n, win = int(3 * odr), int(1.0 * odr)
    an = np.linalg.norm(acc[:n], axis=1) / ACC_LSB
    wn = np.linalg.norm(gyr[:n], axis=1) / GYR_LSB
    quiet = (np.abs(an - 1) < 0.1) & (wn < 20)
    run = 0
    for q in quiet:
        run = run + 1 if q else 0
        if run >= win:
            return True
    return False


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("csv", type=pathlib.Path)
    ap.add_argument("--set", action="append", default=[], metavar="NAME=VALUE",
                    help=f"detector setting; names: {', '.join(config_names())}")
    ap.add_argument("--axes", action="store_true", help="guess the stick's long axis from the swings")
    ap.add_argument("--plot", action="store_true", help="plot |a|, |gyro|, roll and pitch with the hits")
    ap.add_argument("--start", type=float, help="plot from this time (s)")
    ap.add_argument("--end", type=float, help="plot up to this time (s)")
    ap.add_argument("--quiet", action="store_true", help="summary only")
    ap.add_argument("--no-prime", action="store_true",
                    help="don't lead in with a still second when the capture starts moving")
    args = ap.parse_args()

    d, marks, meta = read_capture(args.csv)
    odr = float(meta.get("odr_hz", 896.8))
    if args.axes:
        axes_report(d, odr)
        return 0

    # Settings the capture was recorded with (log_imu.py --det), then --set on top.
    settings = {k[4:]: int(v) for k, v in meta.items() if k.startswith("det_")}
    settings.update(parse_settings(args.set))
    try:
        det = Detector(odr, settings)
    except ValueError as e:
        raise SystemExit(str(e))
    cfg = det.config()
    t_s = d["t_s"]
    t_us = d["t_us"].astype(np.int64)
    acc = np.rint(np.stack([d["ax_g"], d["ay_g"], d["az_g"]], axis=1) * ACC_LSB).astype(int)
    gyr = np.rint(np.stack([d["gx_dps"], d["gy_dps"], d["gz_dps"]], axis=1) * GYR_LSB).astype(int)

    hits, damps, calibrated_at = [], [], None
    if not args.no_prime and not starts_still(acc, gyr, odr):
        # The stick was moving when the capture started (it had calibrated
        # before). Lead in with 1.2 s lying still in the first sample's
        # direction, so the detector calibrates (gyro bias taken as 0).
        g = acc[0] / max(np.linalg.norm(acc[0]), 1) * ACC_LSB
        a0 = np.rint(g).astype(int).tolist()
        n = int(1.2 * odr)
        t_lead = int(t_us[0]) - n * int(1e6 / odr)
        for k in range(n):
            ev, _ = det.feed(a0, [0, 0, 0], (t_lead + k * int(1e6 / odr)) & 0xFFFFFFFF)
            if ev & EV_CALIBRATED:
                calibrated_at = t_s[0]
        print("  the stick was moving at the start: replay leads in with 1.2 s still "
              "(gyro bias taken as 0; --no-prime to skip)")
    ang = np.zeros((len(t_s), 3)) if args.plot else None
    for i in range(len(t_s)):
        ev, h = det.feed(acc[i].tolist(), gyr[i].tolist(), int(t_us[i]))
        if ev & EV_CALIBRATED and calibrated_at is None:
            calibrated_at = t_s[i]
        if h:
            h["t_s"] = t_s[i]
            (damps if h.get("damp") else hits).append(h)
        if ang is not None:
            ang[i] = det.angles()

    changed = {k: v for k, v in cfg.items() if k in settings}
    print(f"{args.csv.name}: {len(t_s)} samples, {t_s[-1]:.1f} s at {odr} Hz"
          f"{' | settings ' + ', '.join(f'{k}={v}' for k, v in changed.items()) if changed else ''}")
    if calibrated_at is None:
        print("  never calibrated (the stick was never still for 1 s): no hits possible. "
              "Start each capture with the stick lying still.")
        return 1
    print(f"  calibrated at {calibrated_at:.2f} s")

    buttons = [m[0] for m in marks if m[1] == "button"]
    if not args.quiet:
        sel = ANGLE_NAMES[cfg["angle"]]
        print(f"  {'t (s)':>8}  drum  vel  swing  impact   roll  pitch    yaw   gap")
        events = ([(h["t_s"], "hit", h) for h in hits] + [(b, "button", None) for b in buttons] +
                  [(h["t_s"], "damp", h) for h in damps])
        for t, kind, h in sorted(events, key=lambda e: e[0]):
            if kind == "button":
                print(f"  {t:8.3f}  ---- BOOT marker ----")
                continue
            if kind == "damp":
                print(f"  {t:8.3f}  damp drum {h['drum']}")
                continue
            gap = "" if h["since_last_ms"] == 0xFFFF else f"{h['since_last_ms']:5d}"
            print(f"  {t:8.3f}  {h['drum']:4d}  {h['velocity']:3d}  {h['swing_dps']:5d}  "
                  f"{h['impact_mg'] / 1000:5.1f}g  {h['roll_deg']:5.1f}  {h['pitch_deg']:5.1f}  "
                  f"{h['yaw_deg']:5.1f}  {gap}")
        print(f"  (drum picked by {sel}: bounds "
              f"{[cfg['bound1_deg'], cfg['bound2_deg'], cfg['bound3_deg']][:cfg['n_drums'] - 1]})")

    print(f"  {len(hits)} hits, {len(damps)} damps", end="")
    live = args.csv.with_name(args.csv.stem + "_hits.csv")
    if live.exists():
        with live.open() as f:
            n_live = sum(1 for _ in csv.DictReader(f))
        print(f" (the stick detected {n_live} live)", end="")
    print()
    if hits:
        vel = [h["velocity"] for h in hits]
        sw = [h["swing_dps"] for h in hits]
        gaps = [h["since_last_ms"] for h in hits if h["since_last_ms"] != 0xFFFF]
        print(f"  velocity min {min(vel)} median {statistics.median(vel):.0f} max {max(vel)} | "
              f"swing min {min(sw)} median {statistics.median(sw):.0f} max {max(sw)} dps")
        if gaps:
            print(f"  gap between hits: min {min(gaps)} ms, median {statistics.median(gaps):.0f} ms "
                  f"({1000 / statistics.median(gaps):.1f} hits/s)")
        for k in range(cfg["n_drums"]):
            sel = [h for h in hits if h["drum"] == k]
            if sel:
                r = [h["roll_deg"] for h in sel]
                p = [h["pitch_deg"] for h in sel]
                print(f"  drum {k}: {len(sel):3d} hits | roll {min(r):6.1f}..{max(r):6.1f} | "
                      f"pitch {min(p):6.1f}..{max(p):6.1f}")

    if args.plot:
        import matplotlib.pyplot as plt
        lo = args.start if args.start is not None else t_s[0]
        hi = args.end if args.end is not None else t_s[-1]
        m = (t_s >= lo) & (t_s <= hi)
        an = np.linalg.norm(acc, axis=1) / ACC_LSB
        wn = np.linalg.norm(gyr, axis=1) / GYR_LSB
        fig, ax = plt.subplots(3, 1, sharex=True, figsize=(13, 8))
        ax[0].plot(t_s[m], an[m], lw=0.7)
        ax[0].axhline(1 + cfg["impact_mg"] / 1000, color="r", ls=":", lw=0.8, label="impact_mg")
        ax[0].set_ylabel("|a| (g)")
        ax[1].plot(t_s[m], wn[m], lw=0.7)
        ax[1].axhline(cfg["min_swing_dps"], color="r", ls=":", lw=0.8)
        ax[1].set_ylabel("|gyro| (dps)")
        ax[2].plot(t_s[m], ang[m, 0], lw=0.8, label="roll")
        ax[2].plot(t_s[m], ang[m, 1], lw=0.8, label="pitch")
        for b in [cfg["bound1_deg"], cfg["bound2_deg"], cfg["bound3_deg"]][:cfg["n_drums"] - 1]:
            ax[2].axhline(b, color="k", ls=":", lw=0.8)
        ax[2].set_ylabel("angle (deg)")
        ax[2].legend(loc="upper right")
        colors = ["tab:red", "tab:purple", "tab:orange", "tab:brown"]
        for h in hits:
            if lo <= h["t_s"] <= hi:
                for a in ax:
                    a.axvline(h["t_s"], color=colors[h["drum"]], lw=0.6, alpha=0.7)
                ax[0].annotate(str(h["velocity"]), (h["t_s"], an[m].max()), fontsize=7, ha="center")
        for b in buttons:
            if lo <= b <= hi:
                for a in ax:
                    a.axvline(b, color="g", lw=1.0)
        ax[2].set_xlabel("t (s)")
        fig.suptitle(f"{args.csv.name}: {len(hits)} hits (line colour = drum, number = velocity)")
        plt.tight_layout()
        plt.show()
    return 0


if __name__ == "__main__":
    sys.exit(main())
