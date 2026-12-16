// TimPenny stick firmware: power latch, IMU, hit detection, ESP-NOW link, screen.
// One build for both sticks: the side (Tim/Penny) is a setting (settings.h).
#include "battery.h"
#include "board.h"
#include "display.h"
#include "console.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "imu.h"
#include "radio.h"
#include "settings.h"
#include "ui.h"

static const char *TAG = "main";

// Interrupts are serviced on the core that installs them. Wi-Fi owns core 0,
// so the I2C bus (board_init) and the IMU poll timer (imu_start) are set up
// from a task on core 1, next to the IMU task. Measured with the radio busy:
// installed on core 0 they cost 0.5 % of samples and 1.7 ms reads.
typedef esp_err_t (*init_fn_t)(void);
typedef struct {
    init_fn_t fn;
    esp_err_t result;
    TaskHandle_t caller;
} core1_job_t;

static void core1_job(void *arg)
{
    core1_job_t *job = arg;
    job->result = job->fn();
    xTaskNotifyGive(job->caller);
    vTaskDelete(NULL);
}

static esp_err_t run_on_core1(init_fn_t fn)
{
    core1_job_t job = {.fn = fn, .caller = xTaskGetCurrentTaskHandle()};
    if (xTaskCreatePinnedToCore(core1_job, "init1", 4096, &job, 10, NULL, 1) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    return job.result;
}

void app_main(void)
{
    // Latch power first: on battery the board turns off as soon as the PWR
    // button is released unless EXIO6 is high.
    if (run_on_core1(board_init) != ESP_OK) {
        ESP_LOGE(TAG, "board init failed; power latch may not be held");
    }
    if (settings_init() != ESP_OK) {
        ESP_LOGE(TAG, "settings (NVS) failed; using defaults");
    }
    ESP_ERROR_CHECK(console_init());
    if (battery_init() != ESP_OK) {
        ESP_LOGE(TAG, "battery ADC failed");
    }
    // Before the IMU: the LCD reset and backlight enable share its I2C bus.
    // LVGL then runs on core 0 and never touches that bus again.
    if (display_start(ui_create) != ESP_OK) {
        ESP_LOGE(TAG, "display failed; playing still works");
    }

    if (run_on_core1(imu_start) != ESP_OK) {
        ESP_LOGE(TAG, "IMU failed to start; console still available");
    }
    if (radio_start() != ESP_OK) {
        ESP_LOGE(TAG, "radio failed to start; logging still available");
    }
    ESP_ERROR_CHECK(console_start());
}
