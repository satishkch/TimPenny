// TimPenny serial log framing (stick -> host over USB serial).
//
// Pure C with no ESP-IDF dependencies, so it also builds on the host for tests.
// tools/tp_stream.py mirrors every struct and constant here; keep them in sync.
//
// Wire format, little-endian:
//
//   0xA5 0x5A | type:u8 | len:u8 | payload[len] | crc:u16
//
// crc = CRC-16/CCITT-FALSE (poly 0x1021, init 0xFFFF) over type, len, payload.
// Python: binascii.crc_hqx(bytes([type, len]) + payload, 0xFFFF).
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "tp_hitdet.h"

#ifdef __cplusplus
extern "C" {
#endif

#define TP_FRAME_SYNC0       0xA5
#define TP_FRAME_SYNC1       0x5A
#define TP_FRAME_OVERHEAD    6      // 2 sync + type + len + 2 crc
#define TP_FRAME_MAX_PAYLOAD 255
#define TP_LOG_PROTO_VERSION 1

typedef enum {
    TP_FRAME_SAMPLE = 0x01,  // tp_sample_t
    TP_FRAME_MARKER = 0x02,  // tp_marker_t
    TP_FRAME_TEXT   = 0x03,  // UTF-8 log text, no terminator
    TP_FRAME_INFO   = 0x04,  // tp_info_t
    TP_FRAME_STATS  = 0x05,  // tp_stats_t
    TP_FRAME_HIT    = 0x06,  // tp_det_hit_t (tp_hitdet.h): the detector's full result
} tp_frame_type_t;

// One IMU sample: raw register values plus timing.
typedef struct __attribute__((packed)) {
    uint32_t t_us;      // esp_timer time when the read started (wraps after ~71 min)
    uint32_t imu_ts;    // QMI8658 24-bit sample counter (+1 per output sample)
    int16_t  acc[3];    // raw; divide by tp_info_t.acc_lsb_per_g
    int16_t  gyr[3];    // raw; divide by tp_info_t.gyr_lsb_per_dps
} tp_sample_t;

typedef enum {
    TP_MARK_HIT    = 1,  // the on-stick hit detector fired; value = MIDI velocity
    TP_MARK_BUTTON = 2,  // BOOT button pressed (manual "I hit now" marker)
    TP_MARK_DAMP   = 3,  // the on-stick damp detector fired (twist flick); value = drum
} tp_mark_kind_t;

typedef struct __attribute__((packed)) {
    uint32_t t_us;
    uint8_t  kind;      // tp_mark_kind_t
    uint8_t  reserved;
    uint16_t value;
} tp_marker_t;

typedef struct __attribute__((packed)) {
    uint8_t  proto_version;   // TP_LOG_PROTO_VERSION
    uint8_t  stick_id;        // TP_STICK_ID_L / _R
    uint16_t odr_hz_x10;      // e.g. 8968 for 896.8 Hz
    uint16_t acc_lsb_per_g;   // 2048 at ±16 g
    uint16_t gyr_lsb_per_dps; // 16 at ±2048 dps
    uint16_t poll_us;         // IMU poll timer period
    uint16_t hit_thr_mg;      // hit detector impact threshold (tp_det_cfg_t.impact_mg)
    uint16_t refractory_ms;
    char     name[16];        // "TimPenny Tim", NUL-padded
    char     fw[8];           // TP_FW_VERSION, NUL-padded
} tp_info_t;

typedef struct __attribute__((packed)) {
    uint32_t t_us;
    uint32_t samples;       // new samples read
    uint32_t dup_polls;     // polls that found no new sample (expected; poll is faster than ODR)
    uint32_t gaps;          // samples lost (counter jumped by more than 1)
    uint32_t i2c_errors;
    uint32_t stream_drops;  // frames dropped because the USB output buffer was full
    uint16_t max_read_us;   // worst I2C burst read time since the last stats frame
    uint16_t ts_glitches;   // IMU sample counter went backwards (corrupt read), saturating
} tp_stats_t;

// CRC-16/CCITT-FALSE. Pass 0xFFFF as crc to start.
uint16_t tp_crc16(const uint8_t *data, size_t len, uint16_t crc);

// Encode one frame into out. Returns the encoded length, or 0 if it doesn't fit.
size_t tp_frame_encode(uint8_t type, const void *payload, size_t len,
                       uint8_t *out, size_t out_cap);

#ifdef __cplusplus
}
#endif
