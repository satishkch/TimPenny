#include "hub_power.h"

#include <stdbool.h>

#include "driver/gpio.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hub_display.h"

static const char *TAG = "power";

#define PIN_PWR_KEY   GPIO_NUM_5     // pressed = low (pull-up)
#define PIN_BAT_EN    GPIO_NUM_2     // 1 = keep the battery connected
#define POLL_MS       20
#define HINT_MS       1000           // "keep holding" after this long
#define OFF_MS        3000

static volatile int s_state;          // 0 waiting for the first release, 1 ready
static volatile int s_held_ms;

void hub_power_debug(int *state, int *held_ms)
{
    *state = s_state;
    *held_ms = s_held_ms;
}

static void power_task(void *arg)
{
    // The press that switched the Hub on may still be held: wait for the
    // first release before counting.
    while (gpio_get_level(PIN_PWR_KEY) == 0) {
        vTaskDelay(pdMS_TO_TICKS(POLL_MS));
    }
    s_state = 1;
    int held_ms = 0;
    bool hinted = false;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(POLL_MS));
        if (gpio_get_level(PIN_PWR_KEY) != 0) {
            if (hinted) {
                hub_display_notice(NULL, 0);           // let go early
            }
            held_ms = 0;
            hinted = false;
            continue;
        }
        held_ms += POLL_MS;
        s_held_ms = held_ms;
        if (held_ms >= HINT_MS && !hinted) {
            hinted = true;
            hub_display_notice("Keep holding\nto switch off", 0);
        }
        if (held_ms == OFF_MS) {
            // Release the latch now; the power only drops once PWR is let go
            // (while it's held the button itself keeps the board powered,
            // seen on hardware: still running with BAT_EN low until release).
            ESP_LOGI(TAG, "PWR held %d ms: power off on release", OFF_MS);
            gpio_set_level(PIN_BAT_EN, 0);
            hub_display_notice("Let go to\nswitch off", 0);
            while (gpio_get_level(PIN_PWR_KEY) == 0) {
                vTaskDelay(pdMS_TO_TICKS(POLL_MS));
            }
            vTaskDelay(pdMS_TO_TICKS(1500));
            // Still running: something other than the latch powers the board.
            gpio_set_level(PIN_BAT_EN, 1);
            ESP_LOGI(TAG, "still on after release: latch set again");
            hub_display_notice("Still powered\n(USB?)\nUnplug, then hold", 5000);
            held_ms = 0;
            hinted = false;
        }
    }
}

esp_err_t hub_power_start(void)
{
    gpio_config_t in = {
        .pin_bit_mask = 1ULL << PIN_PWR_KEY,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    esp_err_t err = gpio_config(&in);
    if (err != ESP_OK) {
        return err;
    }
    return xTaskCreatePinnedToCore(power_task, "power", 3072, NULL, 2, NULL, 0) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}
