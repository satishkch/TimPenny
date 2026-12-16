// Stick screens (SPEC "Stick firmware" 5):
//   - power-on picker: instrument, then which hand; starts by itself after a
//     few seconds with the last choice;
//   - play screen: passive (the palm covers it), touch locked; a full-screen
//     flash on each hit; "Hold still" until calibrated;
//   - setup: lay the stick flat and hold the screen 2 s. Hand, pad/air,
//     sensitivity. Closes on Done, after 30 s untouched, or on the first hit.
#pragma once

#include <stdint.h>

void ui_create(void);       // display_start() calls it in the LVGL task

// From any task: show "straight ahead set" for a moment.
void ui_notify_home(void);

// Test: redraw the whole screen as fast as it goes for this long (worst case
// for the IMU timing).
void ui_stress(uint32_t seconds);

// Test: blink the whole screen white once a second, to check by eye that
// frames reach the panel.
void ui_blink(uint32_t seconds);

// LVGL memory pool use, sampled every few seconds in the LVGL task.
void ui_mem(uint32_t *used_pct, uint32_t *max_used_bytes, uint32_t *total_bytes);
