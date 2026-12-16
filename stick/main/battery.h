// Battery voltage on GPIO4 (ADC1 channel 3, divider 200k/100k: V_bat = V_adc x 3),
// as in the V2 demo (components/adc_bsp). docs/pinmap-349.md.
#pragma once

#include <stdint.h>

#include "esp_err.h"

esp_err_t battery_init(void);
uint16_t battery_mv(void);          // averaged over a few reads; 0 if the ADC failed
uint8_t battery_percent(uint16_t mv);   // rough Li-ion charge from voltage at light load
// The last battery_mv() result, from any task (the screen reads it every
// 5 s; the heartbeat sends this, so the radio never touches the ADC).
uint16_t battery_last_mv(void);
