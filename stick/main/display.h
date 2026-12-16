// Stick display: AXS15231B 172x640 over QSPI, driven by LVGL (docs/pinmap-349.md).
//
// LVGL runs in one task on core 0, away from the IMU task on core 1. The frame
// is rendered in 64-row strips in internal RAM (no PSRAM): over QSPI the panel
// ignores the row address, so every refresh sends the whole screen, top to
// bottom. All LVGL calls happen in that task (ui.c uses an lv_timer), so no
// lock is needed.
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#define DISPLAY_W 172
#define DISPLAY_H 640

// Panel, LVGL and the backlight. Uses the system I2C bus (LCD reset and
// backlight enable on the TCA9554), so call it before imu_start().
// ui_create runs in the LVGL task before the first frame.
esp_err_t display_start(void (*ui_create)(void));

void display_set_brightness(uint8_t level);   // 0..255

uint32_t display_refreshes(void);             // full frames sent so far
uint32_t display_take_max_frame_us(void);     // slowest frame since the last call

// Test (`screen test <s> nospi`): render frames but don't send them, to tell
// rendering cost from transfer cost.
extern volatile bool display_test_no_spi;
