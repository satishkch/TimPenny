// Hub power button (docs/pinmap-154.md): hold PWR (GPIO5, pressed = low) 3 s, then let go, to switch off.
// At 3 s the latch BAT_EN (GPIO2) is released; the power drops when the
// button is let go. If the board is still running 1.5 s later, something
// else powers it: the latch is set again and the screen says so.
#pragma once

#include "esp_err.h"

esp_err_t hub_power_start(void);    // after hub_display_start()

// For the `keys` console command: 0 = waiting for the power-on press to be
// released, 1 = ready; and how long PWR has been held.
void hub_power_debug(int *state, int *held_ms);
