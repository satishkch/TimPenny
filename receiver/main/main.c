// TimPenny Hub firmware: ESP-NOW from the sticks -> USB-MIDI, touchscreen, console.
#include "driver/gpio.h"
#include "esp_log.h"
#include "hub_console.h"
#include "hub_display.h"
#include "hub_link.h"
#include "hub_power.h"
#include "hub_usb.h"
#include "midi_out.h"
#include "timpenny.h"

static const char *TAG = "main";

// Waveshare ESP32-S3-Touch-LCD-1.54 (docs/pinmap-154.md)
#define PIN_BAT_EN   GPIO_NUM_2    // power latch; only matters on battery (hub_power releases it)
#define PIN_LCD_BL   GPIO_NUM_46   // backlight; hub_display turns it on

static void board_init(void)
{
    gpio_config_t out = {
        .pin_bit_mask = (1ULL << PIN_BAT_EN) | (1ULL << PIN_LCD_BL),
        .mode = GPIO_MODE_OUTPUT,
    };
    gpio_config(&out);
    gpio_set_level(PIN_BAT_EN, 1);
    gpio_set_level(PIN_LCD_BL, 0);
}

void app_main(void)
{
    board_init();
    ESP_ERROR_CHECK(midi_out_init());
    ESP_ERROR_CHECK(hub_console_start());
    ESP_ERROR_CHECK(hub_usb_init(hub_console_feed, midi_out_on_mount));
    if (hub_link_start() != ESP_OK) {
        ESP_LOGE(TAG, "radio failed to start");
    }
    if (hub_display_start() != ESP_OK) {
        ESP_LOGE(TAG, "display failed to start");
    }
    if (hub_power_start() != ESP_OK) {
        ESP_LOGE(TAG, "power button failed to start");
    }
    ESP_LOGI(TAG, "%s (%s) fw %s: listening for sticks; type 'help' on this port",
             DEVICE_NAME_HUB, PROJECT_TAGLINE, TP_FW_VERSION);
}
