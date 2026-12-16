#include "display.h"

#include "board.h"
#include "driver/ledc.h"
#include "driver/spi_master.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_lcd_axs15231b.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"

static const char *TAG = "display";

// Pins and bus settings: docs/pinmap-349.md, from the V2 demo (11_FactoryProgram).
#define LCD_HOST        SPI3_HOST
#define PIN_LCD_CS      GPIO_NUM_9
#define PIN_LCD_PCLK    GPIO_NUM_10
#define PIN_LCD_D0      GPIO_NUM_11
#define PIN_LCD_D1      GPIO_NUM_12
#define PIN_LCD_D2      GPIO_NUM_13
#define PIN_LCD_D3      GPIO_NUM_14
#define LCD_PCLK_HZ     (40 * 1000 * 1000)
#define STRIP_ROWS      64
#define STRIP_BYTES     (DISPLAY_W * STRIP_ROWS * 2)

#define BL_TIMER        LEDC_TIMER_3
#define BL_CHANNEL      LEDC_CHANNEL_1

#define LVGL_TASK_CORE  0
#define LVGL_TASK_PRIO  2      // below Wi-Fi and the radio link task
#define LVGL_MIN_MS     5
#define LVGL_MAX_MS     100

// Same init commands as the V2 demo: sleep out, display on.
static const axs15231b_lcd_init_cmd_t s_init_cmds[] = {
    {0x11, (uint8_t[]){0x00}, 0, 100},
    {0x29, (uint8_t[]){0x00}, 0, 100},
};

static esp_lcd_panel_handle_t s_panel;
static lv_display_t *s_disp;
static void (*s_ui_create)(void);
static TaskHandle_t s_caller;
static volatile uint32_t s_frames;
static volatile uint32_t s_max_frame_us;
static int64_t s_frame_start;
volatile bool display_test_no_spi;          // test: render but don't send

static uint32_t tick_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static bool on_trans_done(esp_lcd_panel_io_handle_t io, esp_lcd_panel_io_event_data_t *e, void *ctx)
{
    lv_display_flush_ready((lv_display_t *)ctx);
    return false;
}

static void flush_cb(lv_display_t *disp, const lv_area_t *a, uint8_t *px)
{
    if (a->y1 == 0) {
        s_frame_start = esp_timer_get_time();
    }
    lv_draw_sw_rgb565_swap(px, lv_area_get_size(a));    // panel wants big-endian RGB565
    if (display_test_no_spi) {
        lv_display_flush_ready(disp);
    } else {
        esp_lcd_panel_draw_bitmap(s_panel, a->x1, a->y1, a->x2 + 1, a->y2 + 1, px);
    }
    if (lv_display_flush_is_last(disp)) {
        uint32_t us = (uint32_t)(esp_timer_get_time() - s_frame_start);
        if (us > s_max_frame_us) {
            s_max_frame_us = us;
        }
        s_frames++;
    }
}

// The panel can only take whole frames over QSPI (it ignores the row address
// and continues from the last row), so every change redraws the full screen.
// LVGL then renders it as STRIP_ROWS-row strips, top to bottom.
static void on_invalidate(lv_event_t *e)
{
    lv_area_t *a = lv_event_get_param(e);
    // LVGL also sends this event to probe how strip heights round
    // (lv_refr.c get_max_row: x1 = x2 = y1 = 0). Leave the probe alone, or the
    // strip height comes out 0. No real widget here is a 1-px column at x = 0.
    if (a->x1 == 0 && a->x2 == 0 && a->y1 == 0) {
        return;
    }
    a->x1 = 0;
    a->y1 = 0;
    a->x2 = DISPLAY_W - 1;
    a->y2 = DISPLAY_H - 1;
}

static void backlight_init(void)
{
    ledc_timer_config_t t = {
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .duty_resolution = LEDC_TIMER_8_BIT,
        .timer_num = BL_TIMER,
        .freq_hz = 50 * 1000,
        .clk_cfg = LEDC_SLOW_CLK_RC_FAST,
    };
    ESP_ERROR_CHECK_WITHOUT_ABORT(ledc_timer_config(&t));
    ledc_channel_config_t c = {
        .gpio_num = BOARD_PIN_LCD_BL,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = BL_CHANNEL,
        .timer_sel = BL_TIMER,
        .duty = 255,                 // inverted: 255 = dark
    };
    ESP_ERROR_CHECK_WITHOUT_ABORT(ledc_channel_config(&c));
}

void display_set_brightness(uint8_t level)
{
    ledc_set_duty(LEDC_LOW_SPEED_MODE, BL_CHANNEL, 255 - level);   // inverted (pinmap)
    ledc_update_duty(LEDC_LOW_SPEED_MODE, BL_CHANNEL);
}

static esp_err_t panel_init(void)
{
    spi_bus_config_t bus = {
        .data0_io_num = PIN_LCD_D0,
        .data1_io_num = PIN_LCD_D1,
        .sclk_io_num = PIN_LCD_PCLK,
        .data2_io_num = PIN_LCD_D2,
        .data3_io_num = PIN_LCD_D3,
        .max_transfer_sz = STRIP_BYTES,
    };
    ESP_RETURN_ON_ERROR(spi_bus_initialize(LCD_HOST, &bus, SPI_DMA_CH_AUTO), TAG, "spi bus");

    esp_lcd_panel_io_spi_config_t io_cfg = {
        .cs_gpio_num = PIN_LCD_CS,
        .dc_gpio_num = -1,
        .spi_mode = 3,
        .pclk_hz = LCD_PCLK_HZ,
        .trans_queue_depth = 10,
        .lcd_cmd_bits = 32,
        .lcd_param_bits = 8,
        .flags.quad_mode = true,
    };
    esp_lcd_panel_io_handle_t io;
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_spi(LCD_HOST, &io_cfg, &io), TAG, "panel io");

    axs15231b_vendor_config_t vendor = {
        .init_cmds = s_init_cmds,
        .init_cmds_size = sizeof s_init_cmds / sizeof s_init_cmds[0],
        .flags.use_qspi_interface = 1,
    };
    esp_lcd_panel_dev_config_t dev = {
        .reset_gpio_num = -1,               // reset is on the TCA9554 (EXIO5)
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
        .vendor_config = &vendor,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_axs15231b(io, &dev, &s_panel), TAG, "panel");

    // Reset sequence from the V2 demo: 1 -> 30 ms -> 0 -> 250 ms -> 1 -> 30 ms.
    board_exio_set(EXIO_LCD_RST, true);
    vTaskDelay(pdMS_TO_TICKS(30));
    board_exio_set(EXIO_LCD_RST, false);
    vTaskDelay(pdMS_TO_TICKS(250));
    board_exio_set(EXIO_LCD_RST, true);
    vTaskDelay(pdMS_TO_TICKS(30));
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(s_panel), TAG, "panel init");

    lv_init();
    lv_tick_set_cb(tick_ms);
    s_disp = lv_display_create(DISPLAY_W, DISPLAY_H);
    lv_display_set_color_format(s_disp, LV_COLOR_FORMAT_RGB565);
    void *b1 = heap_caps_malloc(STRIP_BYTES, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    void *b2 = heap_caps_malloc(STRIP_BYTES, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    ESP_RETURN_ON_FALSE(b1 && b2, ESP_ERR_NO_MEM, TAG, "strip buffers");
    lv_display_set_buffers(s_disp, b1, b2, STRIP_BYTES, LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(s_disp, flush_cb);
    lv_display_add_event_cb(s_disp, on_invalidate, LV_EVENT_INVALIDATE_AREA, NULL);

    const esp_lcd_panel_io_callbacks_t cbs = {.on_color_trans_done = on_trans_done};
    ESP_RETURN_ON_ERROR(esp_lcd_panel_io_register_event_callbacks(io, &cbs, s_disp), TAG, "io cb");
    return ESP_OK;
}

static void lvgl_task(void *arg)
{
    s_ui_create();
    lv_refr_now(s_disp);                    // first frame before the light comes on
    xTaskNotifyGive(s_caller);
    for (;;) {
        uint32_t ms = lv_timer_handler();
        if (ms < LVGL_MIN_MS) {
            ms = LVGL_MIN_MS;
        } else if (ms > LVGL_MAX_MS) {
            ms = LVGL_MAX_MS;
        }
        vTaskDelay(pdMS_TO_TICKS(ms));
    }
}

esp_err_t display_start(void (*ui_create)(void))
{
    backlight_init();
    ESP_RETURN_ON_ERROR(panel_init(), TAG, "panel");
    s_ui_create = ui_create;
    s_caller = xTaskGetCurrentTaskHandle();
    if (xTaskCreatePinnedToCore(lvgl_task, "lvgl", 6144, NULL, LVGL_TASK_PRIO, NULL, LVGL_TASK_CORE) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    // Boost on after the first frame (as the demo does), then the light up.
    board_exio_set(EXIO_BL_EN, true);
    display_set_brightness(200);
    ESP_LOGI(TAG, "%dx%d, %d-row strips in internal RAM", DISPLAY_W, DISPLAY_H, STRIP_ROWS);
    return ESP_OK;
}

uint32_t display_refreshes(void)
{
    return s_frames;
}

uint32_t display_take_max_frame_us(void)
{
    uint32_t v = s_max_frame_us;
    s_max_frame_us = 0;
    return v;
}
