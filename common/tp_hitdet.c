#include "tp_hitdet.h"

#include <math.h>
#include <string.h>

#define DEG2RAD 0.017453292519943295f
#define RAD2DEG 57.29577951308232f

// Still = over ~1 s, |a| stays within this band and each gyro axis this steady.
#define STILL_SECONDS     1.0f
#define STILL_ACC_SPAN_G  0.04f
#define STILL_GYR_SD_DPS  2.0f
#define STILL_GYR_STEP_DPS 8.0f   // turning more than this restarts the block at once
// Tip end: during swings faster than this, the pull along the stick (minus
// gravity) averages +1.5..1.9 g towards the wrist in every capture.
#define TIP_SWING_DPS     400.0f
#define TIP_MAX_G         6.0f      // not during an impact
#define TIP_ALPHA         0.01f     // ~ one stroke's worth of swing samples
#define TIP_DECIDE_G      0.5f
// "Up" correction from the accelerometer, only when it sees just gravity.
#define TILT_KP           4.5f       // rad/s per rad of tilt error: ~0.2 s time constant
#define UP_ACC_BAND_G     0.08f
#define UP_MAX_DPS        150.0f
#define AIR_TIMEOUT_S     0.3f

// ------------------------------------------------------------ config

typedef struct {
    const char *name;
    size_t off;
    int min, max;
} field_t;

#define F(n, lo, hi) {#n, offsetof(tp_det_cfg_t, n), lo, hi}
static const field_t FIELDS[] = {
    F(mode, 0, 1),
    F(long_axis, -3, 3),
    F(impact_mg, 200, 16000),
    F(jerk_mg, 0, 32000),
    F(rearm_mg, 0, 16000),
    F(min_swing_dps, 0, 2000),
    F(air_swing_dps, 10, 2000),
    F(air_stop_pct, 1, 99),
    F(refractory_ms, 0, 1000),
    F(swing_window_ms, 2, 250),
    F(angle_lag_ms, 0, 250),
    F(vel_min_dps, 0, 2000),
    F(vel_max_dps, 1, 2100),
    F(vel_floor, 1, 127),
    F(vel_curve_pct, 10, 500),
    F(angle, 0, 2),
    F(n_drums, 1, TP_DET_MAX_DRUMS),
    F(bound1_deg, -360, 360),
    F(bound2_deg, -360, 360),
    F(bound3_deg, -360, 360),
    F(invert, 0, 1),
    F(yaw_track_pct, 0, 100),
    F(yaw_gap_deg, 10, 180),
    F(damp_dps, 0, 2000),
    F(damp_ms, 5, 300),
    F(damp_mute_ms, 0, 500),
    F(damp_refractory_ms, 0, 2000),
};
#undef F
#define N_FIELDS (sizeof FIELDS / sizeof FIELDS[0])

void tp_det_cfg_default(tp_det_cfg_t *c)
{
    *c = (tp_det_cfg_t){
        .mode = TP_DET_MODE_PAD,
        // Tuned from captures of real strokes (docs/tuning.md).
        .long_axis = -1,           // -x points to the tip (replay.py --axes)
        .impact_mg = 3000,         // pillow strokes: 3.6-7 g; bumps mostly fail the swing test
        .jerk_mg = 0,              // off: a pillow slows the stick over ~30 ms, no sharp spike
        .rearm_mg = 1500,
        .min_swing_dps = 250,
        .air_swing_dps = 400,
        .air_stop_pct = 50,
        .refractory_ms = 70,       // the rebound re-crosses the threshold ~30 ms later
        .swing_window_ms = 100,
        .angle_lag_ms = 10,
        .vel_min_dps = 300,
        .vel_max_dps = 1500,
        .vel_floor = 10,
        .vel_curve_pct = 100,
        .angle = TP_DET_ANGLE_YAW, // drums ~55 deg apart in yaw; roll and pitch don't separate
        .n_drums = 2,
        .bound1_deg = 0,
        .bound2_deg = 30,
        .bound3_deg = 60,
        .invert = 1,               // yaw is + to the left; drum 0 (G2) is the left drum
        .yaw_track_pct = 20,
        .yaw_gap_deg = 55,         // both hands put the drums ~55 deg apart
        // Damp, from twist-flick captures (docs/how-it-works.md#damp):
        // flicks twist 1,000-2,000 deg/s for ~100 ms; playing stays under ~900
        // and only for a moment. 600 for 40 ms caught all 84 flicks and nothing
        // in the stroke, roll and bump captures.
        .damp_dps = 600,
        .damp_ms = 40,
        .damp_mute_ms = 100,       // the flick's own jolt fired a hit 20-60 ms later
        .damp_refractory_ms = 500, // the twist back comes 170-410 ms later
    };
}

static const field_t *find_field(const char *name)
{
    for (size_t i = 0; i < N_FIELDS; i++) {
        if (!strcmp(FIELDS[i].name, name)) {
            return &FIELDS[i];
        }
    }
    return NULL;
}

bool tp_det_cfg_set(tp_det_cfg_t *cfg, const char *name, int value)
{
    const field_t *f = find_field(name);
    if (!f || value < f->min || value > f->max || (!strcmp(name, "long_axis") && value == 0)) {
        return false;
    }
    *(int *)((char *)cfg + f->off) = value;
    return true;
}

bool tp_det_cfg_get(const tp_det_cfg_t *cfg, const char *name, int *value)
{
    const field_t *f = find_field(name);
    if (!f) {
        return false;
    }
    *value = *(const int *)((const char *)cfg + f->off);
    return true;
}

const char *tp_det_cfg_name(int index)
{
    return index >= 0 && (size_t)index < N_FIELDS ? FIELDS[index].name : NULL;
}

// ------------------------------------------------------------ helpers

static float clampf(float v, float lo, float hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

static void normalize(float v[3])
{
    float n = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (n > 1e-6f) {
        v[0] /= n; v[1] /= n; v[2] /= n;
    }
}

static int16_t ddeg(float deg)
{
    return (int16_t)lrintf(clampf(deg, -3276.0f, 3276.0f) * 10.0f);
}

// Roll and pitch of a stick-frame "up" vector, for the configured long axis.
// ------------------------------------------------------------ orientation
//
// q = rotation from the stick frame to the room (w, x, y, z; room z = up).
// The gyro turns it; the accelerometer corrects only the tilt (never the
// heading) while it sees just gravity. Heading is read from q directly, so
// strokes that trace loops don't leave a yaw residue each time (a simple
// "sum the rotation about vertical" did: ~15 deg per stroke in a left hand).

static void q_normalize(float q[4])
{
    float n = sqrtf(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    for (int i = 0; i < 4; i++) {
        q[i] /= n;
    }
}

static void q_mul(const float a[4], const float b[4], float out[4])
{
    float r[4] = {
        a[0] * b[0] - a[1] * b[1] - a[2] * b[2] - a[3] * b[3],
        a[0] * b[1] + a[1] * b[0] + a[2] * b[3] - a[3] * b[2],
        a[0] * b[2] - a[1] * b[3] + a[2] * b[0] + a[3] * b[1],
        a[0] * b[3] + a[1] * b[2] - a[2] * b[1] + a[3] * b[0],
    };
    memcpy(out, r, sizeof r);
}

// Room "up" expressed in the stick frame (third row of the rotation matrix).
static void q_up(const float q[4], float up[3])
{
    float w = q[0], x = q[1], y = q[2], z = q[3];
    up[0] = 2 * (x * z - w * y);
    up[1] = 2 * (y * z + w * x);
    up[2] = 1 - 2 * (x * x + y * y);
}

// The tip direction (long axis) in the room (column k of the rotation matrix).
static void q_tip(const float q[4], int long_axis, float out[3])
{
    float w = q[0], x = q[1], y = q[2], z = q[3];
    int k = (long_axis < 0 ? -long_axis : long_axis) - 1;
    float s = long_axis < 0 ? -1.0f : 1.0f;
    float col[3][3] = {
        {1 - 2 * (y * y + z * z), 2 * (x * y + w * z), 2 * (x * z - w * y)},
        {2 * (x * y - w * z), 1 - 2 * (x * x + z * z), 2 * (y * z + w * x)},
        {2 * (x * z + w * y), 2 * (y * z - w * x), 1 - 2 * (x * x + y * y)},
    };
    for (int i = 0; i < 3; i++) {
        out[i] = s * col[k][i];
    }
}

// Compass-free heading of the tip in the room, degrees (+ = turned left).
// Returns false when the tip points almost straight up or down.
static bool q_heading(const float q[4], int long_axis, float *deg)
{
    float t[3];
    q_tip(q, long_axis, t);
    if (t[0] * t[0] + t[1] * t[1] < 0.03f) {      // within ~10 deg of vertical
        return false;
    }
    *deg = atan2f(t[1], t[0]) * RAD2DEG;
    return true;
}

// Orientation whose "up" is the measured gravity direction g (stick frame),
// with the tip heading kept as it was.
static void q_set_tilt(tp_det_t *d, const float g[3])
{
    float u[3] = {g[0], g[1], g[2]};
    normalize(u);
    // Shortest rotation taking u (stick frame up) to room z.
    float ax[3] = {u[1], -u[0], 0};               // u x z
    float s = sqrtf(ax[0] * ax[0] + ax[1] * ax[1]);
    float ang = atan2f(s, u[2]);
    float qt[4] = {1, 0, 0, 0};
    if (s > 1e-6f) {
        float h = sinf(ang / 2) / s;
        qt[0] = cosf(ang / 2); qt[1] = ax[0] * h; qt[2] = ax[1] * h; qt[3] = 0;
    } else if (u[2] < 0) {
        qt[0] = 0; qt[1] = 1;                     // upside down: turn about x
    }
    float h_old, h_new;
    if (d->n && q_heading(d->q, d->cfg->long_axis, &h_old) && q_heading(qt, d->cfg->long_axis, &h_new)) {
        float half = (h_old - h_new) * DEG2RAD / 2;
        float qz[4] = {cosf(half), 0, 0, sinf(half)};
        q_mul(qz, qt, qt);
    }
    memcpy(d->q, qt, sizeof qt);
    q_normalize(d->q);
    q_up(d->q, d->up);
}

static void up_angles(const tp_det_cfg_t *cfg, const float up[3], float *roll, float *pitch)
{
    int k = (cfg->long_axis < 0 ? -cfg->long_axis : cfg->long_axis) - 1;
    float s = cfg->long_axis < 0 ? -1.0f : 1.0f;
    *pitch = asinf(clampf(s * up[k], -1.0f, 1.0f)) * RAD2DEG;
    if (k == 2) {
        *roll = atan2f(up[0], up[1]) * RAD2DEG;
    } else {
        int w = k == 0 ? 1 : 0;              // the other in-plane axis; z is the screen normal
        *roll = atan2f(s * up[w], up[2]) * RAD2DEG;
    }
}

static float wrap180(float a)
{
    while (a > 180.0f) a -= 360.0f;
    while (a < -180.0f) a += 360.0f;
    return a;
}

uint8_t tp_det_velocity(const tp_det_cfg_t *cfg, float swing_dps)
{
    float span = (float)(cfg->vel_max_dps - cfg->vel_min_dps);
    float x = span > 0 ? clampf((swing_dps - cfg->vel_min_dps) / span, 0.0f, 1.0f)
                       : (swing_dps >= cfg->vel_max_dps ? 1.0f : 0.0f);
    float v = cfg->vel_floor + (127 - cfg->vel_floor) * powf(x, cfg->vel_curve_pct / 100.0f);
    int iv = (int)lrintf(v);
    return (uint8_t)(iv < 1 ? 1 : iv > 127 ? 127 : iv);
}

uint8_t tp_det_drum(const tp_det_cfg_t *cfg, const float angles_deg[3])
{
    float a = angles_deg[cfg->angle];
    int bounds[3] = {cfg->bound1_deg, cfg->bound2_deg, cfg->bound3_deg};
    int idx = 0;
    for (int i = 0; i < cfg->n_drums - 1; i++) {
        if (a >= bounds[i]) {
            idx = i + 1;
        }
    }
    if (cfg->invert) {
        idx = cfg->n_drums - 1 - idx;
    }
    return (uint8_t)idx;
}

void tp_det_set_drum_count(tp_det_cfg_t *cfg, int n)
{
    if (n < 1) {
        n = 1;
    } else if (n > TP_DET_MAX_DRUMS) {
        n = TP_DET_MAX_DRUMS;
    }
    // Spacing between neighbouring drums: 55 deg measured with two drums
    // in captures; four drums span ~120 deg between the outer ones (an
    // estimate), so 40. Also sets yaw_gap_deg, which drift tracking uses.
    static const int spacing[TP_DET_MAX_DRUMS + 1] = {55, 55, 55, 55, 40};
    int gap = cfg->yaw_gap_deg = spacing[n];
    int b[3] = {0, gap, 2 * gap};                    // n = 2: split at 0
    if (n == 3) {
        b[0] = -gap / 2, b[1] = gap - gap / 2, b[2] = 2 * gap;
    } else if (n == 4) {
        b[0] = -gap, b[1] = 0, b[2] = gap;
    }
    cfg->bound1_deg = b[0];
    cfg->bound2_deg = b[1];
    cfg->bound3_deg = b[2];
    __asm__ volatile("" ::: "memory");               // bounds stored before the count
    cfg->n_drums = n;
}

// ------------------------------------------------------------ detector

void tp_det_init(tp_det_t *d, const tp_det_cfg_t *cfg, float odr_hz,
                 float acc_lsb_per_g, float gyr_lsb_per_dps)
{
    memset(d, 0, sizeof *d);
    d->cfg = cfg;
    d->acc_scale = 1.0f / acc_lsb_per_g;
    d->gyr_scale = 1.0f / gyr_lsb_per_dps;
    d->dt = 1.0f / odr_hz;
    d->up[2] = 1.0f;
    d->q[0] = 1.0f;
    d->armed = true;
    d->still_min_a = 1e9f;
    d->tip_sign = cfg->long_axis < 0 ? -1 : 1;     // until swings say otherwise
}

void tp_det_home(tp_det_t *d)
{
    float h;
    if (q_heading(d->q, d->cfg->long_axis, &h)) {
        d->home_heading = h;
    }
    d->yaw_center = 0;
}

// Where hits on this drum are expected, on the chosen angle (before invert):
// the middle of its range, or yaw_gap/2 outside the outer bounds.
static float drum_center(const tp_det_cfg_t *cfg, int raw_idx)
{
    int b[3] = {cfg->bound1_deg, cfg->bound2_deg, cfg->bound3_deg};
    int last = cfg->n_drums - 1;
    if (raw_idx == 0) {
        return b[0] - cfg->yaw_gap_deg / 2.0f;
    }
    if (raw_idx == last) {
        return b[last - 1] + cfg->yaw_gap_deg / 2.0f;
    }
    return (b[raw_idx - 1] + b[raw_idx]) / 2.0f;
}

void tp_det_angles(const tp_det_t *d, float out[3])
{
    up_angles(d->cfg, d->up, &out[0], &out[1]);
    float h;
    out[2] = q_heading(d->q, d->cfg->long_axis, &h) ? wrap180(h - d->home_heading - d->yaw_center)
                                                     : d->last_yaw;
}

void tp_det_up(const tp_det_t *d, float out[3])
{
    memcpy(out, d->up, sizeof d->up);
}

static int window_samples(const tp_det_t *d, int ms)
{
    int n = (int)(ms / 1000.0f / d->dt + 0.5f);
    return n < 1 ? 1 : n >= TP_DET_RING ? TP_DET_RING - 1 : n;
}

static void still_reset(tp_det_t *d)
{
    d->still_n = 0;
    memset(d->still_sum_a, 0, sizeof d->still_sum_a);
    memset(d->still_sum_g, 0, sizeof d->still_sum_g);
    memset(d->still_sumsq_g, 0, sizeof d->still_sumsq_g);
    d->still_min_a = 1e9f;
    d->still_max_a = 0;
}

// Returns true when a still second just ended (bias and "up" re-measured).
static bool track_still(tp_det_t *d, const float a[3], float a_norm, const float g_raw[3])
{
    // Restart the block as soon as the stick turns, not only at its end, so
    // calibration comes STILL_SECONDS after the stick settles (it could take
    // twice that when a block started while the stick was being put down).
    if (d->still_n == 0) {
        memcpy(d->still_g0, g_raw, sizeof d->still_g0);
    } else {
        for (int i = 0; i < 3; i++) {
            float dg = g_raw[i] - d->still_g0[i];
            if (dg > STILL_GYR_STEP_DPS || dg < -STILL_GYR_STEP_DPS) {
                still_reset(d);
                memcpy(d->still_g0, g_raw, sizeof d->still_g0);
                break;
            }
        }
    }
    for (int i = 0; i < 3; i++) {
        d->still_sum_a[i] += a[i];
        d->still_sum_g[i] += g_raw[i];
        d->still_sumsq_g[i] += g_raw[i] * g_raw[i];
    }
    d->still_min_a = a_norm < d->still_min_a ? a_norm : d->still_min_a;
    d->still_max_a = a_norm > d->still_max_a ? a_norm : d->still_max_a;
    if (d->still_max_a - d->still_min_a > STILL_ACC_SPAN_G) {
        still_reset(d);                    // moved: start a new block
        return false;
    }
    if (++d->still_n < (int)(STILL_SECONDS / d->dt)) {
        return false;
    }
    bool steady = true;
    float mean_g[3];
    for (int i = 0; i < 3; i++) {
        mean_g[i] = d->still_sum_g[i] / d->still_n;
        float var = d->still_sumsq_g[i] / d->still_n - mean_g[i] * mean_g[i];
        steady &= var < STILL_GYR_SD_DPS * STILL_GYR_SD_DPS;
    }
    if (steady) {
        memcpy(d->bias, mean_g, sizeof mean_g);
        q_set_tilt(d, d->still_sum_a);     // exact tilt; heading unchanged
    }
    still_reset(d);
    return steady;
}

int tp_det_feed(tp_det_t *d, const int16_t acc[3], const int16_t gyr[3], uint32_t t_us,
                tp_det_hit_t *hit)
{
    const tp_det_cfg_t *cfg = d->cfg;
    int ev = 0;
    float a[3], g_raw[3], w[3];
    for (int i = 0; i < 3; i++) {
        a[i] = acc[i] * d->acc_scale;
        g_raw[i] = gyr[i] * d->gyr_scale;
        w[i] = g_raw[i] - d->bias[i];
    }
    float a_norm = sqrtf(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
    float w_norm = sqrtf(w[0] * w[0] + w[1] * w[1] + w[2] * w[2]);

    if (d->n == 0) {                       // first sample: start level with gravity
        q_set_tilt(d, a);
        memcpy(d->last_a, a, sizeof a);
    }

    // Orientation: turn q by the gyro, plus a tilt-only nudge towards the
    // accelerometer when it sees just gravity (a x up_est is perpendicular to
    // up, so it never changes the heading).
    float wr[3] = {w[0] * DEG2RAD, w[1] * DEG2RAD, w[2] * DEG2RAD};
    if (fabsf(a_norm - 1.0f) < UP_ACC_BAND_G && w_norm < UP_MAX_DPS) {
        float an[3] = {a[0] / a_norm, a[1] / a_norm, a[2] / a_norm};
        const float *v = d->up;
        wr[0] += TILT_KP * (an[1] * v[2] - an[2] * v[1]);
        wr[1] += TILT_KP * (an[2] * v[0] - an[0] * v[2]);
        wr[2] += TILT_KP * (an[0] * v[1] - an[1] * v[0]);
    }
    float qw[4] = {0, wr[0], wr[1], wr[2]}, dq[4];
    q_mul(d->q, qw, dq);
    for (int i = 0; i < 4; i++) {
        d->q[i] += 0.5f * dq[i] * d->dt;
    }
    q_normalize(d->q);
    q_up(d->q, d->up);


    if (track_still(d, a, a_norm, g_raw) && !d->calibrated) {
        d->calibrated = true;
        tp_det_home(d);                    // first rest = straight ahead
        ev |= TP_DET_EV_CALIBRATED;
    }

    // Per sample: arithmetic only (no trig), so a cold flash cache can't make
    // the IMU task late. Angles are worked out from ring_q on a hit.

    uint32_t i = d->n % TP_DET_RING;
    // Swing speed = rotation across the stick. Twisting about its own length
    // (the long axis) moves the tip very little, and is what most bumps are.
    int k_long = (cfg->long_axis < 0 ? -cfg->long_axis : cfg->long_axis) - 1;
    float w_across2 = w_norm * w_norm - w[k_long] * w[k_long];
    d->ring_w[i] = w_across2 > 0 ? sqrtf(w_across2) : 0;

    // Tip end: average the pull along the stick (minus gravity) while it
    // swings; it points away from the wrist, so its sign gives the tip.
    if (w_across2 > TIP_SWING_DPS * TIP_SWING_DPS && a_norm < TIP_MAX_G) {
        float pull = a[k_long] - d->up[k_long];
        d->tip_pull += (pull - d->tip_pull) * TIP_ALPHA;
        if (d->tip_pull > TIP_DECIDE_G) {
            d->tip_sign = -1;
        } else if (d->tip_pull < -TIP_DECIDE_G) {
            d->tip_sign = 1;
        }
    }
    memcpy(d->ring_q[i], d->q, sizeof d->q);

    // Damp: twist about the long axis, fast and held for damp_ms in one
    // direction. Strokes twist that fast only for a moment.
    bool damped = false;
    if (cfg->damp_dps > 0) {
        float tw = w[k_long];
        int dir = tw > cfg->damp_dps ? 1 : tw < -cfg->damp_dps ? -1 : 0;
        if (dir && dir == d->damp_dir) {
            d->damp_run++;
        } else {
            d->damp_run = dir ? 1 : 0;
            d->damp_dir = (int8_t)dir;
        }
        bool damp_refr = d->have_damp &&
                         (uint32_t)(t_us - d->last_damp_us) < cfg->damp_refractory_ms * 1000u;
        if (d->calibrated && dir && d->damp_run == window_samples(d, cfg->damp_ms) && !damp_refr) {
            damped = true;
            d->have_damp = true;
            d->last_damp_us = t_us;
        }
    }
    bool muted = d->have_damp && (uint32_t)(t_us - d->last_damp_us) < cfg->damp_mute_ms * 1000u;

    bool refractory = d->have_hit && (uint32_t)(t_us - d->last_hit_us) < cfg->refractory_ms * 1000u;
    bool fire = false;
    float impact_mg = 0, swing = 0;
    int ws = window_samples(d, cfg->swing_window_ms);
    if (ws > (int)d->n) {
        ws = (int)d->n;
    }

    if (cfg->mode == TP_DET_MODE_PAD) {
        float dev_mg = fabsf(a_norm - 1.0f) * 1000.0f;
        float dx = a[0] - d->last_a[0], dy = a[1] - d->last_a[1], dz = a[2] - d->last_a[2];
        float jerk_mg = sqrtf(dx * dx + dy * dy + dz * dz) * 1000.0f;
        if (!d->armed && dev_mg < cfg->rearm_mg) {
            d->armed = true;
        }
        if (d->calibrated && d->armed && !refractory && dev_mg > cfg->impact_mg &&
            (cfg->jerk_mg == 0 || jerk_mg > cfg->jerk_mg)) {
            d->armed = false;              // one trigger per impact, hit or not
            for (int k = 1; k <= ws; k++) {     // samples before this one
                float v = d->ring_w[(d->n - k) % TP_DET_RING];
                swing = v > swing ? v : swing;
            }
            fire = swing >= cfg->min_swing_dps;
            impact_mg = dev_mg;
        }
    } else {
        // How fast the tip is going down, straight from the gyro: the turn
        // rate about the horizontal axis up x tip, scaled by cos(elevation)
        // (its length). No angles, so it's steady with the tip near vertical.
        float t[3] = {0, 0, 0};
        t[k_long] = (float)d->tip_sign;    // learned from swings (either way round)
        const float *u = d->up;
        float h[3] = {u[1] * t[2] - u[2] * t[1], u[2] * t[0] - u[0] * t[2], u[0] * t[1] - u[1] * t[0]};
        float down = w[0] * h[0] + w[1] * h[1] + w[2] * h[2];
        if (d->air_active) {
            if (down > d->air_peak) {
                d->air_peak = down;
                d->air_peak_n = d->n;
            }
            if (d->n - d->air_peak_n > (uint32_t)(AIR_TIMEOUT_S / d->dt)) {
                d->air_active = false;
            } else if (down < d->air_peak * cfg->air_stop_pct / 100.0f) {
                d->air_active = false;
                for (int k = 0; k <= ws; k++) {
                    float v = d->ring_w[(d->n - k) % TP_DET_RING];
                    swing = v > swing ? v : swing;
                }
                fire = d->calibrated && !refractory;
            }
        } else if (down > cfg->air_swing_dps && !refractory) {
            d->air_active = true;
            d->air_peak = down;
            d->air_peak_n = d->n;
        }
    }

    if (fire && muted) {
        fire = false;                      // the damp flick's own jolt
    }
    if (damped) {
        *hit = (tp_det_hit_t){.t_us = t_us, .drum = d->last_drum};
        ev |= TP_DET_EV_DAMP;
    }

    if (fire) {
        int lag = window_samples(d, cfg->angle_lag_ms);
        if (cfg->angle_lag_ms == 0 || lag > (int)d->n) {
            lag = 0;
        }
        uint32_t j = (d->n - lag) % TP_DET_RING;
        float ang[3];
        float up_j[3], h;
        q_up(d->ring_q[j], up_j);
        up_angles(cfg, up_j, &ang[0], &ang[1]);
        if (q_heading(d->ring_q[j], cfg->long_axis, &h)) {
            d->last_yaw = wrap180(h - d->home_heading - d->yaw_center);
        }
        ang[2] = d->last_yaw;
        uint8_t drum = tp_det_drum(cfg, ang);
        if (cfg->angle == TP_DET_ANGLE_YAW && cfg->yaw_track_pct && cfg->n_drums > 1) {
            // Follow slow yaw drift: move the centre so this drum's hits land
            // where they're expected.
            int raw = cfg->invert ? cfg->n_drums - 1 - drum : drum;
            float err = ang[2] - drum_center(cfg, raw);
            d->yaw_center = wrap180(d->yaw_center + err * cfg->yaw_track_pct / 100.0f);
        }
        uint32_t since = d->have_hit ? (t_us - d->last_hit_us) / 1000u : 0xFFFF;
        *hit = (tp_det_hit_t){
            .t_us = t_us,
            .drum = drum,
            .velocity = tp_det_velocity(cfg, swing),
            .swing_dps = (uint16_t)clampf(swing, 0, 65535),
            .impact_mg = (uint16_t)clampf(impact_mg, 0, 65535),
            .roll_ddeg = ddeg(ang[0]),
            .pitch_ddeg = ddeg(ang[1]),
            .yaw_ddeg = ddeg(ang[2]),
            .since_last_ms = (uint16_t)(since > 0xFFFF ? 0xFFFF : since),
        };
        d->have_hit = true;
        d->last_hit_us = t_us;
        d->last_drum = drum;
        ev |= TP_DET_EV_HIT;
    }

    memcpy(d->last_a, a, sizeof a);
    d->n++;
    return ev;
}

int tp_det_tip_sign(const tp_det_t *d)
{
    return d->tip_sign;
}

size_t tp_det_sizeof(void)
{
    return sizeof(tp_det_t);
}
