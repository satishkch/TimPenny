// Text commands on the Hub's CDC debug port. Type `help` for the list.
#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "esp_err.h"

esp_err_t hub_console_start(void);

// Feed raw bytes from the CDC port (called from the USB task).
void hub_console_feed(const char *data, size_t len);

// The test-note generator (1 note per second, alternating drums).
// Off at boot; `test on` starts it.
void hub_test_notes_enable(bool on);
bool hub_test_notes_enabled(void);
