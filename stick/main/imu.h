// IMU acquisition: a gptimer wakes a high-priority task pinned to core 1, which
// burst-reads the QMI8658 and drops polls that found no new sample.
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "qmi8658.h"
#include "tp_frame.h"
#include "tp_hitdet.h"

typedef struct {
    uint32_t samples;
    uint32_t dup_polls;
    uint32_t gaps;
    uint32_t i2c_errors;
    uint32_t ts_glitches;   // sample counter went backwards (corrupt read)
    uint16_t max_read_us;   // reset by imu_take_max_read_us()
} imu_stats_t;

esp_err_t imu_start(void);

void imu_get_stats(imu_stats_t *out);
uint16_t imu_take_max_read_us(void);

qmi_odr_t imu_odr(void);
uint16_t imu_poll_us(void);
esp_err_t imu_set_odr(qmi_odr_t odr);     // also adjusts the poll period
esp_err_t imu_set_poll_us(uint16_t us);

// Send detector hits to the Hub as HITs (on by default).
void imu_set_send_hits(bool on);
bool imu_send_hits(void);

// Hit detector (common/include/tp_hitdet.h). The config is read by the IMU
// task on every sample; change it with tp_det_cfg_set() (single int writes).
tp_det_cfg_t *imu_det_cfg(void);
void imu_det_home(void);            // yaw = 0 at the current heading
void imu_det_recalibrate(void);     // forget bias/orientation; hold still again
bool imu_det_calibrated(void);
uint32_t imu_take_det_max_us(void); // slowest tp_det_feed since the last call
void imu_det_angles(float out[3]);  // roll, pitch, yaw in degrees (~14 Hz)

// Last detected hit, for the screen: count goes up by one per hit. Safe from
// any task (single-word reads; a torn drum/velocity pair only costs one frame).
typedef struct {
    uint32_t count;
    uint8_t  drum;
    uint8_t  velocity;
} imu_last_hit_t;
imu_last_hit_t imu_last_hit(void);
imu_last_hit_t imu_last_damp(void);   // the same for damps (velocity 0)

// Lying flat (screen facing up or down, within ~20 deg) and not moving.
// Unlocks the touchscreen (ui.c): a palm can't do that while playing.
// Refreshed ~14 times a second.
bool imu_flat_still(void);

// Tip end learned from swings: +1 / -1 along the long axis (tp_det_tip_sign).
int imu_det_tip_sign(void);
