// Board support for the Waveshare ESP32-S3-Touch-LCD-3.49 V2 (TimPenny sticks).
// Every pin here is from docs/pinmap-349.md (V2 schematic + V2 demo code).
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_err.h"

// System I2C bus (port 0): IMU, RTC, TCA9554, ES8311, ES7210.
#define BOARD_I2C_PORT      0
#define BOARD_I2C_SDA       GPIO_NUM_47
#define BOARD_I2C_SCL       GPIO_NUM_48
#define BOARD_I2C_HZ        400000

#define BOARD_PIN_BOOT      GPIO_NUM_0    // BOOT button, active low
#define BOARD_PIN_PWR       GPIO_NUM_16   // SYS_OUT: PWR button sense, active low
#define BOARD_PIN_LCD_BL    GPIO_NUM_42   // backlight PWM (inverted)

#define BOARD_IMU_ADDR      0x6B
#define BOARD_TCA9554_ADDR  0x20

// TCA9554 expander bits
#define EXIO_TOUCH_INT  0
#define EXIO_BL_EN      1
#define EXIO_IMU_INT1   2
#define EXIO_IMU_INT2   3
#define EXIO_RTC_INT    4
#define EXIO_LCD_RST    5
#define EXIO_SYS_EN     6   // power latch: must stay 1 or the board turns off on battery
#define EXIO_NS_MODE    7   // speaker amp; 0 = off

// Hold backlight off, bring up I2C, latch power. Call first thing in app_main.
esp_err_t board_init(void);

i2c_master_bus_handle_t board_i2c_bus(void);

esp_err_t board_exio_set(uint8_t bit, bool level);

// Drop the power latch. Turns the board off when running on battery;
// does nothing visible on USB power.
esp_err_t board_power_off(void);
