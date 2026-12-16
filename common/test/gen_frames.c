// Host-side generator used by tools/selftest_frames.py: writes a known frame
// sequence to stdout, mixed with junk text, so the Python parser can be checked
// against the real C encoder.
#include <stdio.h>
#include <string.h>

#include "timpenny.h"
#include "tp_frame.h"

static void emit(uint8_t type, const void *p, size_t n)
{
    uint8_t buf[TP_FRAME_MAX_PAYLOAD + TP_FRAME_OVERHEAD];
    size_t len = tp_frame_encode(type, p, n, buf, sizeof buf);
    fwrite(buf, 1, len, stdout);
}

int main(void)
{
    fputs("ESP-ROM boot junk before the stream\r\n", stdout);

    tp_info_t info = {
        .proto_version = TP_LOG_PROTO_VERSION, .stick_id = TP_STICK_ID_R,
        .odr_hz_x10 = 8968, .acc_lsb_per_g = 2048, .gyr_lsb_per_dps = 16,
        .poll_us = 800, .hit_thr_mg = 2500, .refractory_ms = 30,
    };
    strncpy(info.name, DEVICE_NAME_STICK_R, sizeof info.name);
    strncpy(info.fw, TP_FW_VERSION, sizeof info.fw);
    emit(TP_FRAME_INFO, &info, sizeof info);

    for (int i = 0; i < 100; i++) {
        tp_sample_t s = {
            .t_us = 1000000u + (uint32_t)i * 1115u, .imu_ts = 0xFFFFF0u + (uint32_t)i,
            .acc = {(int16_t)i, -2048, (int16_t)(-i)}, .gyr = {16, (int16_t)(i * 3), -32768},
        };
        s.imu_ts &= 0xFFFFFF;  // 24-bit counter wraps inside this run
        emit(TP_FRAME_SAMPLE, &s, sizeof s);
        if (i == 50) {
            tp_marker_t m = {.t_us = s.t_us, .kind = TP_MARK_HIT, .value = 4321};
            emit(TP_FRAME_MARKER, &m, sizeof m);
            fputs("\xA5\x5A garbage that looks like sync", stdout);  // resync test
        }
    }
    const char *txt = "I (123) imu: hello";
    emit(TP_FRAME_TEXT, txt, strlen(txt));
    tp_stats_t st = {.t_us = 2000000, .samples = 100, .dup_polls = 39, .gaps = 1,
                     .i2c_errors = 2, .stream_drops = 3, .max_read_us = 555, .ts_glitches = 7};
    emit(TP_FRAME_STATS, &st, sizeof st);
    tp_det_hit_t h = {.t_us = 3000000, .drum = 1, .velocity = 99, .swing_dps = 1234,
                      .impact_mg = 7654, .roll_ddeg = -123, .pitch_ddeg = 456, .yaw_ddeg = -1799,
                      .since_last_ms = 65535};
    emit(TP_FRAME_HIT, &h, sizeof h);
    return 0;
}
