#include "battery.h"

#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_check.h"
#include "tp_proto.h"

static const char *TAG = "battery";

#define BAT_CHANNEL   ADC_CHANNEL_3     // GPIO4
#define BAT_DIVIDER   3
#define BAT_READS     8

static adc_oneshot_unit_handle_t s_adc;
static adc_cali_handle_t s_cali;
static volatile uint16_t s_last_mv;

esp_err_t battery_init(void)
{
    adc_oneshot_unit_init_cfg_t unit = {.unit_id = ADC_UNIT_1};
    ESP_RETURN_ON_ERROR(adc_oneshot_new_unit(&unit, &s_adc), TAG, "adc unit");
    adc_oneshot_chan_cfg_t ch = {.atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_12};
    ESP_RETURN_ON_ERROR(adc_oneshot_config_channel(s_adc, BAT_CHANNEL, &ch), TAG, "adc channel");
    adc_cali_curve_fitting_config_t cal = {
        .unit_id = ADC_UNIT_1, .atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_12,
    };
    ESP_RETURN_ON_ERROR(adc_cali_create_scheme_curve_fitting(&cal, &s_cali), TAG, "adc cali");
    return ESP_OK;
}

uint16_t battery_mv(void)
{
    if (!s_adc) {
        return 0;
    }
    int sum = 0, n = 0;
    for (int i = 0; i < BAT_READS; i++) {
        int raw, mv;
        if (adc_oneshot_read(s_adc, BAT_CHANNEL, &raw) == ESP_OK &&
            adc_cali_raw_to_voltage(s_cali, raw, &mv) == ESP_OK) {
            sum += mv;
            n++;
        }
    }
    uint16_t mv = n ? (uint16_t)(sum / n * BAT_DIVIDER) : 0;
    s_last_mv = mv;
    return mv;
}

uint8_t battery_percent(uint16_t mv)
{
    return tp_battery_percent(mv);
}

uint16_t battery_last_mv(void)
{
    return s_last_mv;
}
