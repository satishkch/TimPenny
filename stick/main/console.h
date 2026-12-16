// USB serial console for the stick: logs, raw IMU stream and text commands,
// all on the native USB-Serial-JTAG port.
//
// Modes:
//   text (boot default)  logs as plain text, no samples
//   bin                  binary frames (common/include/tp_frame.h); logs become TEXT frames
//   csv                  one text line per sample/marker, for eyeballing in a serial monitor
//
// Commands (newline terminated): help, bin, csv, stop, info, stats,
//   odr <897|1794|448>, poll <us>, off, det [name value], angles, home, recal,
//   link, hit, damp, hb, imuhits (see `help`)
#pragma once

#include <stdint.h>

#include "esp_err.h"
#include "tp_frame.h"
#include "tp_hitdet.h"

esp_err_t console_init(void);

// Start the command, stats and button tasks (call after imu_start).
esp_err_t console_start(void);

void console_emit_sample(const tp_sample_t *s);
void console_emit_marker(uint32_t t_us, uint8_t kind, uint16_t value);
void console_emit_hit(const tp_det_hit_t *hit);
