#include "board.h"

#include "esp_check.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "board";

// TCA9554 registers
#define TCA_REG_INPUT   0x00
#define TCA_REG_OUTPUT  0x01
#define TCA_REG_CONFIG  0x03   // 1 = input, 0 = output

// Outputs: BL_EN, LCD_RST, SYS_EN, NS_MODE. Everything else is an input.
#define TCA_OUTPUT_MASK ((1u << EXIO_BL_EN) | (1u << EXIO_LCD_RST) | \
                         (1u << EXIO_SYS_EN) | (1u << EXIO_NS_MODE))

static i2c_master_bus_handle_t s_bus;
static i2c_master_dev_handle_t s_tca;
static uint8_t s_tca_out;
static SemaphoreHandle_t s_tca_lock;

static esp_err_t tca_write(uint8_t reg, uint8_t val)
{
    uint8_t buf[2] = {reg, val};
    return i2c_master_transmit(s_tca, buf, sizeof buf, 50);
}

esp_err_t board_init(void)
{
    // Backlight off before anything else, as the V2 demo does.
    gpio_config_t bl = {
        .pin_bit_mask = 1ULL << BOARD_PIN_LCD_BL,
        .mode = GPIO_MODE_OUTPUT,
        .pull_down_en = GPIO_PULLDOWN_ENABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&bl), TAG, "backlight gpio");
    gpio_set_level(BOARD_PIN_LCD_BL, 0);

    i2c_master_bus_config_t bus_cfg = {
        .i2c_port = BOARD_I2C_PORT,
        .sda_io_num = BOARD_I2C_SDA,
        .scl_io_num = BOARD_I2C_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,   // board also has 4.7k pull-ups
    };
    ESP_RETURN_ON_ERROR(i2c_new_master_bus(&bus_cfg, &s_bus), TAG, "i2c bus");

    i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = BOARD_TCA9554_ADDR,
        .scl_speed_hz = BOARD_I2C_HZ,
    };
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(s_bus, &dev_cfg, &s_tca), TAG, "tca dev");
    s_tca_lock = xSemaphoreCreateMutex();

    // Set output levels before switching the pins to outputs, so SYS_EN never
    // glitches low: latch power on, LCD out of reset, backlight and amp off.
    s_tca_out = (1u << EXIO_SYS_EN) | (1u << EXIO_LCD_RST);
    esp_err_t err = ESP_FAIL;
    for (int attempt = 0; attempt < 5 && err != ESP_OK; attempt++) {
        err = tca_write(TCA_REG_OUTPUT, s_tca_out);
        if (err == ESP_OK) {
            err = tca_write(TCA_REG_CONFIG, (uint8_t)~TCA_OUTPUT_MASK);
        }
        if (err != ESP_OK) {
            vTaskDelay(pdMS_TO_TICKS(5));
        }
    }
    ESP_RETURN_ON_ERROR(err, TAG, "TCA9554 not responding at 0x%02X", BOARD_TCA9554_ADDR);
    ESP_LOGI(TAG, "power latched (EXIO6=1), backlight off");

    gpio_config_t keys = {
        .pin_bit_mask = (1ULL << BOARD_PIN_BOOT) | (1ULL << BOARD_PIN_PWR),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&keys), TAG, "key gpios");
    return ESP_OK;
}

i2c_master_bus_handle_t board_i2c_bus(void)
{
    return s_bus;
}

esp_err_t board_exio_set(uint8_t bit, bool level)
{
    xSemaphoreTake(s_tca_lock, portMAX_DELAY);
    uint8_t next = level ? (s_tca_out | (1u << bit)) : (s_tca_out & ~(1u << bit));
    esp_err_t err = tca_write(TCA_REG_OUTPUT, next);
    if (err == ESP_OK) {
        s_tca_out = next;
    }
    xSemaphoreGive(s_tca_lock);
    return err;
}

esp_err_t board_power_off(void)
{
    ESP_LOGW(TAG, "powering off (dropping SYS_EN)");
    vTaskDelay(pdMS_TO_TICKS(50));   // let the log line flush
    return board_exio_set(EXIO_SYS_EN, false);
}
