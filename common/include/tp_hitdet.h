// TimPenny hit detector and drum selection (SPEC "Stick firmware" 2-4).
//
// Pure C with no ESP-IDF dependencies: the stick runs it on every IMU sample,
// and tools/tp_det.py compiles the same file on the host to replay captures,
// so tuning from logged strokes uses exactly the code the stick runs.
//
// Per sample it:
//   - tracks gyro bias and the "up" direction whenever the stick is still for
//     ~1 s (startup calibration, then continuous re-calibration);
//   - keeps "up" in the stick's own frame by integrating the gyro, corrected
//     towards the accelerometer when that only sees gravity;
//   - pad mode: fires on an impact (|a| far from 1 g, and a sharp change from
//     the previous sample) that follows a swing;
//   - air mode: fires when a downward swing of the tip (gyro turn rate about
//     the horizontal axis across the stick) slows to air_stop_pct of its peak;
//     which end is the tip is learned from the swings (either way round works);
//   - velocity = peak swing speed (|gyro|) just before the hit, through a curve
//     (an impact can clip the accelerometer at 16 g, the swing can't lie);
//   - drum = which range the chosen stick angle falls in, measured a few
//     samples before the hit (the impact itself shakes the estimate).
//
// Angles, with L the stick's long axis (cfg long_axis, tip direction):
//   pitch: tip elevation above horizontal, -90..90 deg
//   roll:  rotation about L, 0 = screen facing up
//   yaw:   where the tip points left/right (+ = left), relative to where it
//          pointed at the first still moment or tp_det_home(). From a full
//          3-D orientation, so strokes don't add to it; it still drifts slowly
//          with gyro bias (no magnetometer), so hits re-centre it
//          (yaw_track_pct). Hit and angle reports are corrected.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define TP_DET_MAX_DRUMS 4

typedef enum { TP_DET_MODE_PAD = 0, TP_DET_MODE_AIR = 1 } tp_det_mode_t;
typedef enum { TP_DET_ANGLE_ROLL = 0, TP_DET_ANGLE_PITCH = 1, TP_DET_ANGLE_YAW = 2 } tp_det_angle_t;

// Every tunable lives here. Change them by name with tp_det_cfg_set(), which
// the stick's `det` command and tools/replay.py both use.
typedef struct {
    int mode;              // tp_det_mode_t
    int long_axis;         // stick tip direction in IMU axes: 1=+x 2=+y 3=+z, -1=-x ...
    // pad mode
    int impact_mg;         // trigger: | |a| - 1 g | above this
    int jerk_mg;           // ... and |a[n] - a[n-1]| above this (0 = off)
    int rearm_mg;          // next hit only after | |a| - 1 g | fell below this
    int min_swing_dps;     // ... and only if the stick swung at least this fast (rejects bumps)
    // air mode
    int air_swing_dps;     // a downward tip swing faster than this arms it
    int air_stop_pct;      // fires when the swing slowed to this % of its peak
    // both
    int refractory_ms;     // no new hit for this long
    int swing_window_ms;   // look back this far for the peak swing speed
    int angle_lag_ms;      // take the drum angle this long before the hit
    // velocity curve: swing speed -> MIDI velocity 1..127
    int vel_min_dps;       // at or below: vel_floor
    int vel_max_dps;       // at or above: 127
    int vel_floor;
    int vel_curve_pct;     // exponent x100: 100 linear, <100 louder sooner
    // drum selection
    int angle;             // tp_det_angle_t used to pick the drum
    int n_drums;           // 1..TP_DET_MAX_DRUMS
    int bound1_deg, bound2_deg, bound3_deg;   // ascending; drum i below bound(i+1)
    int invert;            // 1 = drum order reversed (drum 0 at the high end of the angle)
    // yaw only: follow slow drift by nudging the centre after each hit so that
    // drum's hits land yaw_gap_deg/2 outside the bound (0 = off)
    int yaw_track_pct;
    int yaw_gap_deg;       // expected spread between neighbouring drums
    // damp: a quick twist of the stick about its own length (either way)
    int damp_dps;          // twist faster than this ... (0 = damp off)
    int damp_ms;           // ... for this long, in one direction
    int damp_mute_ms;      // no hit for this long after a damp (the flick's own jolt)
    int damp_refractory_ms;  // no new damp for this long (the twist back)
} tp_det_cfg_t;

void tp_det_cfg_default(tp_det_cfg_t *cfg);

// Set/get a field by name. Returns false for an unknown name or a value out of range.
bool tp_det_cfg_set(tp_det_cfg_t *cfg, const char *name, int value);
bool tp_det_cfg_get(const tp_det_cfg_t *cfg, const char *name, int *value);
// Field names in order, for listing: returns NULL past the end.
const char *tp_det_cfg_name(int index);

typedef struct __attribute__((packed)) {
    uint32_t t_us;          // when the impact (pad) or the stop (air) happened
    uint8_t  drum;
    uint8_t  velocity;      // 1..127
    uint16_t swing_dps;     // peak rotation rate across the stick in the swing window
    uint16_t impact_mg;     // | |a| - 1 g | at the trigger (pad), 0 in air mode
    int16_t  roll_ddeg;     // angles at hit time - angle_lag_ms, in 0.1 deg
    int16_t  pitch_ddeg;
    int16_t  yaw_ddeg;
    uint16_t since_last_ms; // since the previous hit, saturating
} tp_det_hit_t;

// Events from tp_det_feed (bit mask).
#define TP_DET_EV_HIT        0x01
#define TP_DET_EV_CALIBRATED 0x02   // first still period found: bias and "up" known
#define TP_DET_EV_DAMP       0x04   // twist flick: *hit has t_us and the last hit's drum

#define TP_DET_RING 512             // samples of history (>= 280 ms at 1794 Hz)

typedef struct {
    const tp_det_cfg_t *cfg;
    float acc_scale, gyr_scale;     // raw -> g, raw -> deg/s
    float dt;                       // s per sample
    // calibration
    bool  calibrated;
    float bias[3];                  // deg/s
    int   still_n;                  // samples in the current still block
    float still_sum_a[3], still_sum_g[3], still_sumsq_g[3], still_min_a, still_max_a;
    float still_g0[3];              // gyro at the start of the block
    // orientation
    float q[4];                     // stick -> room rotation (w, x, y, z)
    float up[3];                    // unit "up" in the stick frame (from q)
    float home_heading;             // tip heading at home, deg
    float last_yaw;                 // at the last hit (used if the tip was vertical)
    // Which end is the tip, learned from swings: the pull along the stick
    // (centrifugal) points away from the wrist. Air mode needs it to tell a
    // downswing from an upswing; the stick may be held either way round.
    float tip_pull;                 // running mean along +|long_axis|, g
    int8_t tip_sign;                // +1: tip at +|long_axis|, -1: at -|long_axis|
    float yaw_center;               // drift correction (yaw_track_pct)
    // history rings
    float    ring_w[TP_DET_RING];   // rotation rate across the long axis, deg/s
    float    ring_q[TP_DET_RING][4];   // orientation per sample; angles only worked out on a hit
    uint32_t n;                     // samples fed
    // trigger state
    float    last_a[3];
    bool     armed;
    bool     have_hit;
    uint32_t last_hit_us;
    uint8_t  last_drum;             // of the last hit (what a damp stops)
    // damp
    int      damp_run;              // samples in a row over damp_dps
    int8_t   damp_dir;              // their direction
    bool     have_damp;
    uint32_t last_damp_us;
    // air mode
    bool     air_active;
    float    air_peak;
    uint32_t air_peak_n;
} tp_det_t;

void tp_det_init(tp_det_t *d, const tp_det_cfg_t *cfg, float odr_hz,
                 float acc_lsb_per_g, float gyr_lsb_per_dps);

// Feed one raw sample. Returns TP_DET_EV_* bits; *hit is filled on a hit or
// a damp (never both in one sample).
int tp_det_feed(tp_det_t *d, const int16_t acc[3], const int16_t gyr[3], uint32_t t_us,
                tp_det_hit_t *hit);

void tp_det_home(tp_det_t *d);      // yaw = 0 here

// Tip end as learned from swings: +1 / -1 along the long axis (cfg long_axis
// gives the axis and the starting guess).
int tp_det_tip_sign(const tp_det_t *d);

// Current angles in degrees (roll, pitch, yaw), for display and `angles`.
void tp_det_angles(const tp_det_t *d, float out[3]);
void tp_det_up(const tp_det_t *d, float out[3]);   // unit "up" in IMU axes

uint8_t tp_det_velocity(const tp_det_cfg_t *cfg, float swing_dps);
uint8_t tp_det_drum(const tp_det_cfg_t *cfg, const float angles_deg[3]);

// Number of drums, with the bounds spaced around straight ahead: 2 drums
// split at 0, 3 at -gap/2 and +gap/2 (the middle one straight ahead), 4 at
// -gap, 0, +gap. gap = 55 deg for 2-3 drums, 40 for 4 (outer drums ~120 deg
// apart); it also sets yaw_gap_deg. Safe while the detector runs: the
// bounds are written before the count.
void tp_det_set_drum_count(tp_det_cfg_t *cfg, int n);

size_t tp_det_sizeof(void);         // for the host tools

#ifdef __cplusplus
}
#endif
