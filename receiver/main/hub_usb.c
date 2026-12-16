#include "hub_usb.h"

#include <stdio.h>
#include <string.h>

#include "esp_check.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "soc/rtc_cntl_reg.h"
#include "soc/rtc_cntl_struct.h"
#include "timpenny.h"
#include "tinyusb.h"
#include "tinyusb_cdc_acm.h"
#include "tinyusb_console.h"
#include "tinyusb_default_config.h"

static const char *TAG = "hub_usb";

enum {
    ITF_NUM_CDC = 0,
    ITF_NUM_CDC_DATA,
    ITF_NUM_MIDI,
    ITF_NUM_MIDI_STREAMING,
    ITF_COUNT
};

#define EP_CDC_NOTIF   0x81
#define EP_CDC_OUT     0x02
#define EP_CDC_IN      0x82
#define EP_MIDI_OUT    0x03
#define EP_MIDI_IN     0x83

enum { STR_LANG, STR_MANUFACTURER, STR_PRODUCT, STR_SERIAL, STR_CDC, STR_MIDI, STR_COUNT };

#define CONFIG_TOTAL_LEN (TUD_CONFIG_DESC_LEN + TUD_CDC_DESC_LEN + TUD_MIDI_DESC_LEN)

static const uint8_t s_fs_config[] = {
    TUD_CONFIG_DESCRIPTOR(1, ITF_COUNT, 0, CONFIG_TOTAL_LEN, 0, 100),
    TUD_CDC_DESCRIPTOR(ITF_NUM_CDC, STR_CDC, EP_CDC_NOTIF, 8, EP_CDC_OUT, EP_CDC_IN, 64),
    TUD_MIDI_DESCRIPTOR(ITF_NUM_MIDI, STR_MIDI, EP_MIDI_OUT, EP_MIDI_IN, 64),
};

static char s_serial[13];
static const char *s_strings[STR_COUNT] = {
    [STR_LANG] = (const char[]){0x09, 0x04},   // English (0x0409)
    [STR_MANUFACTURER] = PROJECT_NAME,
    [STR_PRODUCT] = PROJECT_NAME,
    [STR_SERIAL] = s_serial,
    [STR_CDC] = PROJECT_NAME " Debug",
    [STR_MIDI] = PROJECT_NAME,
};

static hub_usb_rx_cb_t s_on_rx;
static hub_usb_mount_cb_t s_on_mount;
static volatile bool s_mounted;

static void on_cdc_rx(int itf, cdcacm_event_t *event)
{
    uint8_t buf[CONFIG_TINYUSB_CDC_RX_BUFSIZE];
    size_t n = 0;
    if (tinyusb_cdcacm_read(itf, buf, sizeof buf, &n) == ESP_OK && n && s_on_rx) {
        s_on_rx((const char *)buf, n);
    }
}

static void on_usb_event(tinyusb_event_t *event, void *arg)
{
    if (event->id == TINYUSB_EVENT_ATTACHED || event->id == TINYUSB_EVENT_DETACHED) {
        s_mounted = event->id == TINYUSB_EVENT_ATTACHED;
        if (s_on_mount) {
            s_on_mount(s_mounted);
        }
    }
}

esp_err_t hub_usb_init(hub_usb_rx_cb_t on_cdc_rx_cb, hub_usb_mount_cb_t on_mount_cb)
{
    s_on_rx = on_cdc_rx_cb;
    s_on_mount = on_mount_cb;

    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_BASE);
    snprintf(s_serial, sizeof s_serial, "%02X%02X%02X%02X%02X%02X",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);

    tinyusb_config_t cfg = TINYUSB_DEFAULT_CONFIG(on_usb_event);
    cfg.descriptor.string = s_strings;
    cfg.descriptor.string_count = STR_COUNT;
    cfg.descriptor.full_speed_config = s_fs_config;
    // Device descriptor: esp_tinyusb's default (Espressif VID 0x303A, auto PID
    // for CDC+MIDI, IAD class because of CDC).
    ESP_RETURN_ON_ERROR(tinyusb_driver_install(&cfg), TAG, "tinyusb install");

    tinyusb_config_cdcacm_t acm = {
        .cdc_port = TINYUSB_CDC_ACM_0,
        .callback_rx = on_cdc_rx,
    };
    ESP_RETURN_ON_ERROR(tinyusb_cdcacm_init(&acm), TAG, "cdc init");
    ESP_RETURN_ON_ERROR(tinyusb_console_init(TINYUSB_CDC_ACM_0), TAG, "console on cdc");
    ESP_LOGI(TAG, "USB up: MIDI '%s' + CDC '%s', serial %s",
             s_strings[STR_MIDI], s_strings[STR_CDC], s_serial);
    return ESP_OK;
}

bool hub_usb_mounted(void)
{
    return s_mounted;
}

void hub_usb_reboot_to_bootloader(void)
{
    ESP_LOGW(TAG, "rebooting into download mode; flash on the USB-Serial-JTAG port");
    vTaskDelay(pdMS_TO_TICKS(100));      // let the log line reach the host
    tud_disconnect();
    vTaskDelay(pdMS_TO_TICKS(100));

    // The internal PHY mux lives in the RTC domain and survives esp_restart(),
    // so route the PHY back to the USB-Serial-JTAG explicitly (sw_usb_phy_sel:
    // 0 = USJ). Then ask the ROM to stay in download mode after the reset.
    RTCCNTL.usb_conf.sw_hw_usb_phy_sel = 1;
    RTCCNTL.usb_conf.sw_usb_phy_sel = 0;
    REG_WRITE(RTC_CNTL_OPTION1_REG, RTC_CNTL_FORCE_DOWNLOAD_BOOT);
    esp_restart();
}
