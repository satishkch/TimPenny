#include "settings.h"

#include <stdio.h>
#include <string.h>

#include "esp_check.h"
#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "timpenny.h"

static const char *TAG = "settings";

#define NVS_NS "tp"

static volatile uint8_t s_side = TP_STICK_ID_L;
static volatile instrument_t s_inst = INSTRUMENT_TIMPANI;
static volatile uint8_t s_mode = TP_DET_MODE_PAD;
static volatile uint8_t s_sens = SETTINGS_SENS_DEFAULT;

// Sensitivity level -> trigger thresholds. Level 3 is what the captures gave
// (pad: impact 3 g; air: 400 deg/s, strokes >= 478, non-strokes <= 298).
static const uint16_t k_impact_mg[] = {4500, 3700, 3000, 2400, 1900};
static const uint16_t k_air_swing_dps[] = {560, 480, 400, 350, 320};

static esp_err_t save_u8(const char *key, uint8_t v)
{
    nvs_handle_t h;
    ESP_RETURN_ON_ERROR(nvs_open(NVS_NS, NVS_READWRITE, &h), TAG, "open");
    esp_err_t err = nvs_set_u8(h, key, v);
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    return err;
}

esp_err_t settings_init(void)
{
    esp_err_t err = nvs_flash_init();          // also used by Wi-Fi for its calibration
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_RETURN_ON_ERROR(nvs_flash_erase(), TAG, "nvs erase");
        err = nvs_flash_init();
    }
    ESP_RETURN_ON_ERROR(err, TAG, "nvs");

    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        uint8_t v;
        if (nvs_get_u8(h, "side", &v) == ESP_OK && (v == TP_STICK_ID_L || v == TP_STICK_ID_R)) {
            s_side = v;
        }
        if (nvs_get_u8(h, "inst", &v) == ESP_OK && v < INSTRUMENT_COUNT) {
            s_inst = (instrument_t)v;
        }
        if (nvs_get_u8(h, "mode", &v) == ESP_OK && (v == TP_DET_MODE_PAD || v == TP_DET_MODE_AIR)) {
            s_mode = v;
        }
        if (nvs_get_u8(h, "sens", &v) == ESP_OK && v >= SETTINGS_SENS_MIN && v <= SETTINGS_SENS_MAX) {
            s_sens = v;
        }
        nvs_close(h);
    }
    return ESP_OK;
}

uint8_t settings_side(void)
{
    return s_side;
}

esp_err_t settings_set_side(uint8_t side)
{
    if (side != TP_STICK_ID_L && side != TP_STICK_ID_R) {
        return ESP_ERR_INVALID_ARG;
    }
    s_side = side;
    return save_u8("side", side);
}

const char *settings_stick_name(void)
{
    return s_side == TP_STICK_ID_R ? STICK_NAME_R : STICK_NAME_L;
}

const char *settings_device_name(void)
{
    return s_side == TP_STICK_ID_R ? DEVICE_NAME_STICK_R : DEVICE_NAME_STICK_L;
}

instrument_t settings_instrument(void)
{
    return s_inst;
}

esp_err_t settings_set_instrument(instrument_t inst)
{
    if (inst >= INSTRUMENT_COUNT) {
        return ESP_ERR_INVALID_ARG;
    }
    s_inst = inst;
    return save_u8("inst", (uint8_t)inst);
}

const char *settings_instrument_name(instrument_t inst)
{
    return inst == INSTRUMENT_TIMPANI ? "timpani" : "?";
}

uint8_t settings_mode(void)
{
    return s_mode;
}

esp_err_t settings_set_mode(uint8_t mode)
{
    if (mode != TP_DET_MODE_PAD && mode != TP_DET_MODE_AIR) {
        return ESP_ERR_INVALID_ARG;
    }
    s_mode = mode;
    return save_u8("mode", mode);
}

uint8_t settings_sensitivity(void)
{
    return s_sens;
}

esp_err_t settings_set_sensitivity(uint8_t level)
{
    if (level < SETTINGS_SENS_MIN || level > SETTINGS_SENS_MAX) {
        return ESP_ERR_INVALID_ARG;
    }
    s_sens = level;
    return save_u8("sens", level);
}

void settings_apply_detector(tp_det_cfg_t *cfg)
{
    // Single int writes: the IMU task reads cfg on every sample.
    int i = s_sens - SETTINGS_SENS_MIN;
    tp_det_cfg_set(cfg, "impact_mg", k_impact_mg[i]);
    tp_det_cfg_set(cfg, "air_swing_dps", k_air_swing_dps[i]);
    tp_det_cfg_set(cfg, "mode", s_mode);
}

// ------------------------------------------------------------ saved detector tweaks
// `det save` keeps every detector setting that differs from the built-in
// default, by name (so a later firmware with new or reordered settings still
// reads it). Settings owned elsewhere are never saved: mode and the
// sensitivity thresholds (setup screen), drum count and bounds (the Hub).

#define DET_KEY       "det"
#define DET_MAX       32

typedef struct {
    char    name[23];
    int8_t  _pad;
    int32_t value;
} det_kv_t;

static det_kv_t s_det[DET_MAX];
static int s_n_det = -1;          // -1 = not loaded yet

static bool det_owned(const char *name)
{
    static const char *const owned[] = {"mode", "impact_mg", "air_swing_dps", "n_drums",
                                        "bound1_deg", "bound2_deg", "bound3_deg", "yaw_gap_deg"};
    for (size_t i = 0; i < sizeof owned / sizeof owned[0]; i++) {
        if (!strcmp(name, owned[i])) {
            return true;
        }
    }
    return false;
}

static void det_load(void)
{
    s_n_det = 0;
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) {
        return;
    }
    size_t len = sizeof s_det;
    if (nvs_get_blob(h, DET_KEY, s_det, &len) == ESP_OK && len % sizeof(det_kv_t) == 0) {
        s_n_det = (int)(len / sizeof(det_kv_t));
        for (int i = 0; i < s_n_det; i++) {
            s_det[i].name[sizeof s_det[i].name - 1] = 0;
        }
    }
    nvs_close(h);
}

int settings_det_apply_saved(tp_det_cfg_t *cfg)
{
    if (s_n_det < 0) {
        det_load();
    }
    int n = 0;
    for (int i = 0; i < s_n_det; i++) {
        if (!det_owned(s_det[i].name) && tp_det_cfg_set(cfg, s_det[i].name, s_det[i].value)) {
            n++;
        } else {
            ESP_LOGW(TAG, "saved det %s=%ld not applied", s_det[i].name, (long)s_det[i].value);
        }
    }
    return n;
}

esp_err_t settings_det_save(const tp_det_cfg_t *cfg)
{
    tp_det_cfg_t def;
    tp_det_cfg_default(&def);
    int n = 0;
    for (int i = 0; tp_det_cfg_name(i) && n < DET_MAX; i++) {
        const char *name = tp_det_cfg_name(i);
        int v, d;
        if (det_owned(name) || !tp_det_cfg_get(cfg, name, &v) || !tp_det_cfg_get(&def, name, &d) || v == d) {
            continue;
        }
        memset(&s_det[n], 0, sizeof s_det[n]);
        snprintf(s_det[n].name, sizeof s_det[n].name, "%s", name);
        s_det[n].value = v;
        n++;
    }
    s_n_det = n;
    nvs_handle_t h;
    ESP_RETURN_ON_ERROR(nvs_open(NVS_NS, NVS_READWRITE, &h), TAG, "open");
    esp_err_t err = n ? nvs_set_blob(h, DET_KEY, s_det, n * sizeof(det_kv_t)) : nvs_erase_key(h, DET_KEY);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        err = ESP_OK;
    }
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    return err;
}

esp_err_t settings_det_forget(void)
{
    s_n_det = 0;
    nvs_handle_t h;
    ESP_RETURN_ON_ERROR(nvs_open(NVS_NS, NVS_READWRITE, &h), TAG, "open");
    esp_err_t err = nvs_erase_key(h, DET_KEY);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        err = ESP_OK;
    }
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    return err;
}

int settings_det_saved(int index, const char **name, int *value)
{
    if (s_n_det < 0) {
        det_load();
    }
    if (index < 0 || index >= s_n_det) {
        return 0;
    }
    *name = s_det[index].name;
    *value = s_det[index].value;
    return 1;
}
