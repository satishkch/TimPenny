#include "touch.h"

#include <string.h>

#include "display.h"
#include "driver/i2c_master.h"
#include "esp_check.h"

static const char *TAG = "touch";

#define TOUCH_PORT   1
#define TOUCH_SDA    GPIO_NUM_17
#define TOUCH_SCL    GPIO_NUM_18
#define TOUCH_ADDR   0x3B
#define TOUCH_HZ     300000
#define TOUCH_TO_MS  20

static i2c_master_dev_handle_t s_dev;

esp_err_t touch_init(void)
{
    i2c_master_bus_config_t bus_cfg = {
        .i2c_port = TOUCH_PORT,
        .sda_io_num = TOUCH_SDA,
        .scl_io_num = TOUCH_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    i2c_master_bus_handle_t bus;
    ESP_RETURN_ON_ERROR(i2c_new_master_bus(&bus_cfg, &bus), TAG, "bus");
    i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = TOUCH_ADDR,
        .scl_speed_hz = TOUCH_HZ,
    };
    return i2c_master_bus_add_device(bus, &dev_cfg, &s_dev);
}

bool touch_read(uint16_t *x, uint16_t *y)
{
    // Demo: write this 11-byte command, read 32 bytes; buf[1] = points (1..4),
    // raw X = ((buf[2] & 0x0f) << 8) | buf[3], raw Y likewise from buf[4..5].
    static const uint8_t cmd[11] = {0xb5, 0xab, 0xa5, 0x5a, 0x00, 0x00, 0x00, 0x0e, 0x00, 0x00, 0x00};
    uint8_t buf[32];
    memset(buf, 0, sizeof buf);
    if (!s_dev || i2c_master_transmit_receive(s_dev, cmd, sizeof cmd, buf, sizeof buf, TOUCH_TO_MS) != ESP_OK) {
        return false;
    }
    if (buf[1] == 0 || buf[1] > 4) {
        return false;
    }
    uint16_t rx = (uint16_t)(((buf[2] & 0x0f) << 8) | buf[3]);
    uint16_t ry = (uint16_t)(((buf[4] & 0x0f) << 8) | buf[5]);
    if (rx > DISPLAY_H) {
        rx = DISPLAY_H;
    }
    if (ry > DISPLAY_W) {
        ry = DISPLAY_W;
    }
    // Demo's portrait mapping: x = raw Y, y = 640 - raw X.
    *x = ry >= DISPLAY_W ? DISPLAY_W - 1 : ry;
    *y = DISPLAY_H - rx >= DISPLAY_H ? DISPLAY_H - 1 : DISPLAY_H - rx;
    return true;
}
