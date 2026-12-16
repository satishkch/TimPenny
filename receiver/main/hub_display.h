// Hub status screen on the 1.54" 240x240 ST7789 (docs/pinmap-154.md):
// MIDI state, per-stick link/loss/RSSI, motion-to-MIDI latency and the last
// few hits, and the drum set. Refreshes 5 times a second from
// hub_link_get_view(). Tap it to open the Drums screen (count and notes).
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

esp_err_t hub_display_start(void);

// Touch check: crosshairs, a dot under the finger, and each touch logged.
void hub_display_touch_test(bool on);

// A message in a box over every screen (from any task). ms = 0 keeps it up
// until the next call; text = NULL hides it.
void hub_display_notice(const char *text, uint32_t ms);
