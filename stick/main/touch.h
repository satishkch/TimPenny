// AXS15231B touch on its own I2C bus (port 1, GPIO17/18), so reading it never
// competes with the IMU on port 0. Pins, address and read sequence from the V2
// demo (docs/pinmap-349.md). Call only from the LVGL task.
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

esp_err_t touch_init(void);

// One read. Returns true while a finger is down; x, y in portrait screen
// coordinates (0..171, 0..639).
bool touch_read(uint16_t *x, uint16_t *y);
