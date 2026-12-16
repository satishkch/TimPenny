# Tuning the hit detector

The defaults work for strokes on a pillow or practice pad, held the way the
[README](../README.md#the-stick) shows. If hits are missed, doubled, land on
the wrong drum, or a bump plays a note, record what you're doing and replay
it through the detector on the computer. The replay compiles the same C file
the stick runs, so what works there works on the stick.

For most players the **sensitivity** on the stick's setup screen is enough
(1 = hard strokes only, 5 = the lightest touch). Use the steps below when it
isn't.

## 1. Record

The stick has to be on its **USB cable**: raw motion only goes over USB (the
radio carries hits). Keep the Hub connected if you want to hear the current
settings while you record.

```bash
python3 tools/log_imu.py --seconds 60 -o captures/pad_single.csv
```

- Start with the stick **lying still for 2 s, pointing at the middle of the
  drums** (that sets calibration and straight ahead), then pick it up.
- Press **BOOT** briefly to drop a marker between sections, for example
  before switching from soft to loud. A capture always runs for `--seconds`.
- `log_imu.py` prints each hit the stick detected, with drum, velocity,
  swing and angles. Note anything that sounds wrong and roughly when.
- `--det mode=1` records in air mode (and the capture remembers it).
- For both sticks at once, run two captures in two terminals, each with
  `--port`.

Useful captures, about 30–60 s each:

| File | What to play |
|---|---|
| `still.csv` | the stick lying on the table: noise floor and gyro bias |
| `pad_single.csv` | single strokes ~1 per second: 10 soft, BOOT, 10 medium, BOOT, 10 loud |
| `pad_rolls.csv` | as fast as you can with one stick, BOOT, then a few slow ones |
| `drum_switch.csv` | 4 strokes on the left drum, BOOT, 4 on the right, BOOT, and so on, reaching the way you naturally would |
| `bumps.csv` | things that should **not** play: pick the stick up, put it down, tap it on the table, wave it |
| `air_*.csv` | the same set in air mode, plus holding the stick ready, raising it slowly and waving it |
| `damp.csv` | a hit, then a damp flick, repeated |

## 2. Look and replay

```bash
python3 tools/plot_imu.py captures/pad_single.csv               # whole capture
python3 tools/plot_imu.py captures/pad_single.csv --start 5 --end 7
python3 tools/replay.py captures/pad_single.csv                 # every hit + summary
python3 tools/replay.py captures/pad_single.csv --axes          # which IMU axis is the stick
python3 tools/replay.py captures/drum_switch.csv --plot         # angles with hits and markers
python3 tools/replay.py captures/pad_rolls.csv --set refractory_ms=90 --set impact_mg=2500
```

The replay lists hits in time order with the BOOT markers, so "10 soft
strokes" should be 10 lines between two markers. In the plot, check whether
the accelerometer **flattens at ±16 g** on loud hits (clipping is expected;
velocity comes from the gyro), and whether every stroke gets exactly one
hit line.

A capture that starts with the stick moving never lies still, so the
replay leads in with a still second (`--no-prime` turns that off).

## 3. Apply on the stick

Once a setting works in the replay, set it on the stick, play, and keep it:

```bash
python3 tools/stick_cmd.py det refractory_ms 90
python3 tools/stick_cmd.py det save
```

`det save` keeps only what differs from the default. `det forget` goes back
to the defaults after the next restart.

## Detector settings

All in `common/tp_hitdet.c`. Defaults, and what they came from:

| Setting | Default | What it does |
|---|---|---|
| `mode` | 0 | 0 pad, 1 air (setup screen) |
| `long_axis` | −1 | which IMU axis points along the stick (−x); `replay.py --axes` finds it |
| `impact_mg` | 3000 | pad: trigger when \| \|a\| − 1 g \| passes this. Pillow strokes reached 3.6–7 g (set by sensitivity) |
| `jerk_mg` | 0 | pad: also require a sharp change per sample. Off: pillows build up over ~30 ms |
| `rearm_mg` | 1500 | the next hit only after the impact falls below this |
| `min_swing_dps` | 250 | pad: the stick must have swung this fast; rejects most bumps |
| `air_swing_dps` | 400 | air: downswing needed. Strokes ≥ 478 °/s, other moves ≤ 298 °/s (set by sensitivity) |
| `air_stop_pct` | 50 | air: fire when the swing has slowed to this % of its peak |
| `refractory_ms` | 70 | no new hit for this long. Rebounds re-crossed the threshold ~30 ms after a hit |
| `swing_window_ms` | 100 | look back this far for the peak swing |
| `angle_lag_ms` | 10 | take the drum angle this long before the impact |
| `vel_min_dps` / `vel_max_dps` | 300 / 1500 | swing speeds mapped to `vel_floor` and 127. Strokes in testing swung 670–1300 °/s |
| `vel_floor` | 10 | the softest velocity |
| `vel_curve_pct` | 100 | 100 linear; below 100 gets louder sooner |
| `angle` | 2 | the angle that picks the drum: 0 roll, 1 pitch, 2 yaw |
| `n_drums`, `bound1_deg`..`bound3_deg` | from the Hub | drum count and boundaries (set on the Hub) |
| `invert` | 1 | drum order reversed (yaw is + to the left, drum 0 is the left drum) |
| `yaw_track_pct` | 20 | how fast each hit pulls the centre to follow drift |
| `yaw_gap_deg` | 55 | the expected spread between neighbouring drums |
| `damp_dps` | 600 | twist faster than this to damp (0 = damp off) |
| `damp_ms` | 40 | ... for this long, in one direction |
| `damp_mute_ms` | 100 | no hit this long after a damp |
| `damp_refractory_ms` | 500 | no new damp this long (the twist back) |

How each part works is in [how-it-works.md](how-it-works.md#the-hit-detector).

## Common fixes

| Symptom | Try |
|---|---|
| Soft strokes missed | sensitivity up, or lower `impact_mg` (pad) / `air_swing_dps` (air) |
| Two notes per stroke | raise `refractory_ms` (keep it under ~80 ms for fast rolls) |
| Picking the stick up plays | sensitivity down, or raise `min_swing_dps` |
| Everything too loud or too soft | move `vel_min_dps` / `vel_max_dps`; `vel_curve_pct` below 100 for louder sooner |
| Wrong drum | hold BOOT 1 s pointing at the middle; if it keeps happening, record `drum_switch.csv` and look at the yaw in `--plot` |
| Damp fires while playing | raise `damp_dps` or `damp_ms` |
| Damp missed | lower `damp_dps`; twist faster and a little longer |
| Air mode plays on the upswing | the stick hasn't learned the tip yet; play a few strokes, then check `det` ("tip end") |
