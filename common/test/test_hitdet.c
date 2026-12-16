// Host test for tp_hitdet: cc -I common/include common/tp_hitdet.c common/test/test_hitdet.c -lm
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "tp_hitdet.h"

#define ODR 896.8f
#define ALSB 2048.0f
#define GLSB 16.0f

static tp_det_t d;
static tp_det_cfg_t cfg;
static uint32_t t_us;
static int hits;
static tp_det_hit_t last;
static int calibrated;

// Feed n samples of accel (g) and gyro (deg/s, plus a fixed bias).
static void feed(int n, float ax, float ay, float az, float gx, float gy, float gz)
{
    for (int i = 0; i < n; i++) {
        int16_t a[3] = {(int16_t)lrintf(ax * ALSB), (int16_t)lrintf(ay * ALSB), (int16_t)lrintf(az * ALSB)};
        int16_t g[3] = {(int16_t)lrintf((gx + 3) * GLSB), (int16_t)lrintf((gy - 2) * GLSB),
                        (int16_t)lrintf(gz * GLSB)};
        tp_det_hit_t h;
        int ev = tp_det_feed(&d, a, g, t_us, &h);
        if (ev & TP_DET_EV_HIT) {
            hits++;
            last = h;
        }
        calibrated |= !!(ev & TP_DET_EV_CALIBRATED);
        t_us += (uint32_t)(1e6f / ODR);
    }
}

// A downstroke: swing about x at `dps` for 60 ms, then an impact of `g` g.
static void stroke(float dps, float g)
{
    feed(54, 0, 0.3f, 1.0f, dps, 0, 0);
    feed(2, 0, 0, g, dps * 0.5f, 0, 0);
    feed(60, 0, 0, 1, 0, 0, 0);
}

int main(void)
{
    tp_det_cfg_default(&cfg);
    // The synthetic strokes below use a stick along +y swinging about x, and
    // pick the drum by roll; the real defaults are checked in test 11.
    cfg.long_axis = 2;
    cfg.angle = TP_DET_ANGLE_ROLL;
    cfg.invert = 0;
    cfg.refractory_ms = 30;
    tp_det_init(&d, &cfg, ODR, ALSB, GLSB);

    // 1. No hits before calibration, even for a big stroke.
    stroke(800, 8);
    assert(hits == 0 && !calibrated);

    // 2. Lying still (screen up) for 1.2 s calibrates and measures the bias.
    feed((int)(1.2f * ODR), 0, 0, 1, 0, 0, 0);
    assert(calibrated);
    assert(fabsf(d.bias[0] - 3) < 0.1f && fabsf(d.bias[1] + 2) < 0.1f);

    // 3. A stroke fires once, with swing speed from the gyro.
    stroke(800, 8);
    assert(hits == 1);
    assert(last.swing_dps >= 790 && last.swing_dps <= 810);
    assert(last.impact_mg > 6000);
    printf("stroke: vel %u swing %u impact %u roll %.1f pitch %.1f\n", last.velocity, last.swing_dps,
           last.impact_mg, last.roll_ddeg / 10.0, last.pitch_ddeg / 10.0);

    // 4. Louder swing -> higher velocity; clamped at 127.
    uint8_t v_soft, v_loud;
    stroke(300, 8); v_soft = last.velocity;
    stroke(1400, 8); v_loud = last.velocity;
    assert(hits == 3 && v_loud > v_soft);
    assert(tp_det_velocity(&cfg, 5000) == 127 && tp_det_velocity(&cfg, 0) == cfg.vel_floor);

    // 5. A bump without a swing (stick knocked on the table) is ignored.
    feed(120, 0, 0, 1, 0, 0, 0);        // longer than the swing look-back
    feed(2, 0, 0, 6, 0, 0, 0);
    feed(60, 0, 0, 1, 0, 0, 0);
    assert(hits == 3);

    // 6. Impact just under the threshold is ignored; just over fires.
    stroke(600, 1 + (cfg.impact_mg - 200) / 1000.0f);
    assert(hits == 3);
    stroke(600, 1 + (cfg.impact_mg + 300) / 1000.0f);
    assert(hits == 4);

    // 7. Refractory: a second impact 20 ms later doesn't fire; one 40 ms later does.
    feed(54, 0, 0.3f, 1, 700, 0, 0);
    feed(1, 0, 0, 8, 0, 0, 0);
    feed(17, 0, 0, 1, 700, 0, 0);
    feed(1, 0, 0, 8, 0, 0, 0);          // ~20 ms after the first
    assert(hits == 5);
    feed(18, 0, 0, 1, 700, 0, 0);
    feed(1, 0, 0, 8, 0, 0, 0);          // ~41 ms after the first
    assert(hits == 6);
    assert(last.since_last_ms >= 38 && last.since_last_ms <= 44);
    feed(60, 0, 0, 1, 0, 0, 0);

    // 8. Drum by roll: tilt the stick 45 deg about its long axis (+y), so "up"
    //    leans into +x; roll goes to +45 and the drum to 1 (bound1 = 20).
    //    (Test 7's long synthetic swings turned "up" past vertical; level it first.)
    cfg.bound1_deg = 20;
    feed((int)(1.2f * ODR), 0, 0, 1, 0, 0, 0);
    stroke(600, 8);
    assert(last.drum == 0 && fabsf(last.roll_ddeg / 10.0f) < 3);
    uint8_t first_drum = last.drum;
    feed((int)(1.2f * ODR), 0.7071f, 0, 0.7071f, 0, 0, 0);   // hold tilted: re-levels "up"
    stroke(600, 8);
    printf("tilted: roll %.1f -> drum %u (was %u)\n", last.roll_ddeg / 10.0, last.drum, first_drum);
    assert(fabsf(last.roll_ddeg / 10.0f - 45) < 6);   // the swing itself turns it a little
    assert(last.drum == 1);

    // 9. Config by name.
    assert(tp_det_cfg_set(&cfg, "impact_mg", 5000) && cfg.impact_mg == 5000);
    assert(!tp_det_cfg_set(&cfg, "impact_mg", 5));
    assert(!tp_det_cfg_set(&cfg, "nope", 1));
    assert(!tp_det_cfg_set(&cfg, "long_axis", 0));
    int v;
    assert(tp_det_cfg_get(&cfg, "n_drums", &v) && v == 2);
    int nf = 0;
    while (tp_det_cfg_name(nf)) nf++;
    assert(nf == 27);

    // 10. Drum boundaries with 3 drums and invert.
    cfg.n_drums = 3; cfg.bound1_deg = -20; cfg.bound2_deg = 20;
    float a1[3] = {-30, 0, 0}, a2[3] = {0, 0, 0}, a3[3] = {30, 0, 0};
    assert(tp_det_drum(&cfg, a1) == 0 && tp_det_drum(&cfg, a2) == 1 && tp_det_drum(&cfg, a3) == 2);
    cfg.invert = 1;
    assert(tp_det_drum(&cfg, a1) == 2 && tp_det_drum(&cfg, a3) == 0);

    // 11. Yaw drum choice with drift tracking (the real defaults: invert, gap 50).
    tp_det_cfg_default(&cfg);
    cfg.long_axis = 2;                  // the synthetic stroke swings about x
    tp_det_init(&d, &cfg, ODR, ALSB, GLSB);
    hits = 0;
    feed((int)(1.2f * ODR), 0, 0, 1, 0, 0, 0);  // calibrate, yaw = 0 here
    #define TURN(deg) feed(100, 0, 0, 1, 0, 0, (deg) / (100 / ODR))   // turn about vertical
    #define YSTROKE() do { feed(54, 0, 0, 1, 500, 0, 0); feed(2, 0, 0, 8, 0, 0, 0); \
                           feed(54, 0, 0, 1, -500, 0, 0); feed(60, 0, 0, 1, 0, 0, 0); } while (0)
    TURN(25); YSTROKE();
    assert(hits == 1 && last.drum == 0);            // left (+yaw) = drum 0
    TURN(-60); YSTROKE();
    assert(hits == 2 && last.drum == 1);            // right
    // Drift: the stick now thinks everything is 15 deg further left. Playing
    // left at +40 and right at -20 moves the centre towards +10.
    TURN(75);
    for (int k = 0; k < 6; k++) {
        YSTROKE(); TURN(-60); YSTROKE(); TURN(60);
    }
    // A right-drum hit at raw yaw +3 would be "left" without tracking.
    TURN(-37); YSTROKE();
    printf("yaw tracking: hit at raw +3 deg -> drum %u, reported yaw %.1f\n", last.drum, last.yaw_ddeg / 10.0);
    assert(last.drum == 1);
    cfg.yaw_track_pct = 0;
    tp_det_home(&d);                    // without tracking, the same spot is drum 0
    TURN(0); YSTROKE();
    assert(last.drum == 0 || fabsf(last.yaw_ddeg / 10.0f) < 1);

    // 12. Air mode: a downward swing of the tip that stops fires once; an
    // upward one, or one slower than air_swing_dps, doesn't. Stick along +y,
    // screen up: turning about -x takes the tip down.
    tp_det_cfg_default(&cfg);
    cfg.mode = TP_DET_MODE_AIR;
    cfg.long_axis = 2;
    tp_det_init(&d, &cfg, ODR, ALSB, GLSB);
    hits = 0;
    feed((int)(1.2f * ODR), 0, 0, 1, 0, 0, 0);
    feed(60, 0, 0, 1, 600, 0, 0);       // tip up 40 deg, stop
    feed(200, 0, 0, 1, 0, 0, 0);
    assert(hits == 0);
    feed(60, 0, 0, 1, -200, 0, 0);      // slow, tip down 13 deg
    feed(200, 0, 0, 1, 0, 0, 0);
    assert(hits == 0);
    feed(40, 0, 0, 1, -600, 0, 0);      // a real stroke: tip back down, stop
    feed(200, 0, 0, 1, 0, 0, 0);
    printf("air stroke: vel %u swing %u\n", last.velocity, last.swing_dps);
    assert(hits == 1 && last.impact_mg == 0 && last.swing_dps > 550 && last.swing_dps < 650);

    // 13. Drum count from the Hub: bounds spaced yaw_gap apart around 0.
    tp_det_cfg_default(&cfg);
    cfg.yaw_gap_deg = 50; cfg.angle = TP_DET_ANGLE_YAW; cfg.invert = 0;
    tp_det_set_drum_count(&cfg, 3);
    assert(cfg.n_drums == 3 && cfg.bound1_deg == -27 && cfg.bound2_deg == 28 && cfg.yaw_gap_deg == 55);
    float y0[3] = {0, 0, -55}, y1[3] = {0, 0, 0}, y2[3] = {0, 0, 55};
    assert(tp_det_drum(&cfg, y0) == 0 && tp_det_drum(&cfg, y1) == 1 && tp_det_drum(&cfg, y2) == 2);
    tp_det_set_drum_count(&cfg, 4);
    assert(cfg.n_drums == 4 && cfg.bound1_deg == -40 && cfg.bound2_deg == 0 && cfg.bound3_deg == 40);
    assert(cfg.yaw_gap_deg == 40);
    float z[4][3] = {{0, 0, -60}, {0, 0, -20}, {0, 0, 20}, {0, 0, 60}};   // outer drums 120 deg apart
    for (int i = 0; i < 4; i++) assert(tp_det_drum(&cfg, z[i]) == i);
    tp_det_set_drum_count(&cfg, 2);
    assert(cfg.n_drums == 2 && cfg.bound1_deg == 0 && cfg.yaw_gap_deg == 55);
    printf("13. drum count ok\n");

    printf("hitdet: all tests passed (%d hits, sizeof %zu)\n", hits, tp_det_sizeof());
    return 0;
}
