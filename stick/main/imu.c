#include "imu.h"
#include "settings.h"

#include "board.h"
#include "console.h"
#include "driver/gptimer.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "radio.h"
#include "sdkconfig.h"
#include "tp_hitdet.h"

static const char *TAG = "imu";

#define IMU_TASK_CORE      1
#define IMU_TASK_PRIO      (configMAX_PRIORITIES - 2)   // below the IPC tasks only
#define IMU_TASK_STACK     4096
#define TS_MASK            0xFFFFFFu

static TaskHandle_t s_task;
static gptimer_handle_t s_timer;
static qmi_odr_t s_odr = QMI_ODR_897HZ;
static uint16_t s_poll_us = CONFIG_TP_IMU_POLL_US;
static imu_stats_t s_stats;
static uint16_t s_max_read_us;
static volatile bool s_send_hits = true;

// Hit detector (common/tp_hitdet.c). The IMU task owns s_det; other tasks ask
// for a home or a restart through the flags.
static tp_det_cfg_t s_cfg;
static tp_det_t s_det;
static volatile bool s_req_home, s_req_reinit;
static volatile bool s_calibrated;
static volatile uint32_t s_hit_count;
static volatile uint8_t s_hit_drum, s_hit_vel;
static volatile uint32_t s_damp_count;
static volatile uint8_t s_damp_drum;
static volatile bool s_flat_still;

#define FLAT_MIN_Z_G     0.94f    // |a_z| / |a|: within ~20 deg of flat
#define FLAT_ACC_BAND_G  0.15f
#define FLAT_MAX_DPS     20.0f
static volatile float s_angles[3];
static volatile uint32_t s_det_max_us;

static void det_init(void)
{
    tp_det_init(&s_det, &s_cfg, qmi_odr_hz_x10(s_odr) / 10.0f, QMI_ACC_LSB_PER_G, QMI_GYR_LSB_PER_DPS);
    s_calibrated = false;
}

static bool IRAM_ATTR on_timer(gptimer_handle_t t, const gptimer_alarm_event_data_t *e, void *ctx)
{
    BaseType_t woken = pdFALSE;
    vTaskNotifyGiveFromISR(s_task, &woken);
    return woken == pdTRUE;
}

static void imu_task(void *arg)
{
    bool have_last = false;
    uint32_t last_ts = 0;
    qmi_sample_t q;

    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);

        int64_t t0 = esp_timer_get_time();
        esp_err_t err = qmi_read(&q);
        if (err == ESP_ERR_NOT_FOUND) {
            s_stats.dup_polls++;
            continue;
        }
        uint32_t read_us = (uint32_t)(esp_timer_get_time() - t0);
        if (read_us > s_max_read_us) {
            s_max_read_us = read_us > 0xFFFF ? 0xFFFF : (uint16_t)read_us;
        }
        if (err != ESP_OK) {
            s_stats.i2c_errors++;
            continue;
        }
        if (have_last) {
            uint32_t step = (q.ts - last_ts) & TS_MASK;
            if (step == 0) {
                s_stats.dup_polls++;
                continue;
            }
            if (step > TS_MASK / 2) {
                // Counter went backwards: a corrupt read. Should never happen
                // with the locking mechanism; counted so we'd notice.
                s_stats.ts_glitches++;
                continue;
            }
            s_stats.gaps += step - 1;
        }
        have_last = true;
        last_ts = q.ts;
        s_stats.samples++;

        tp_sample_t s = {
            .t_us = (uint32_t)t0,
            .imu_ts = q.ts,
            .acc = {q.acc[0], q.acc[1], q.acc[2]},
            .gyr = {q.gyr[0], q.gyr[1], q.gyr[2]},
        };
        console_emit_sample(&s);

        if (s_req_reinit) {
            s_req_reinit = false;
            det_init();
        }
        if (s_req_home) {
            s_req_home = false;
            tp_det_home(&s_det);
        }
        tp_det_hit_t hit;
        int64_t td = esp_timer_get_time();
        int ev = tp_det_feed(&s_det, q.acc, q.gyr, s.t_us, &hit);
        uint32_t det_us = (uint32_t)(esp_timer_get_time() - td);
        if (det_us > s_det_max_us) {
            s_det_max_us = det_us;
        }
        if (ev & TP_DET_EV_HIT) {
            if (s_send_hits) {               // the note first, the logging after
                radio_send_hit(hit.t_us, hit.drum, hit.velocity,
                               hit.swing_dps > INT16_MAX ? INT16_MAX : (int16_t)hit.swing_dps,
                               hit.impact_mg, 0);
            }
            s_hit_drum = hit.drum;
            s_hit_vel = hit.velocity;
            s_hit_count++;                   // last: the screen reads count, then drum
            console_emit_marker(hit.t_us, TP_MARK_HIT, hit.velocity);
            console_emit_hit(&hit);
        }
        if (ev & TP_DET_EV_DAMP) {
            if (s_send_hits) {
                radio_send_damp(hit.t_us, hit.drum);
            }
            s_damp_drum = hit.drum;
            s_damp_count++;
            console_emit_marker(hit.t_us, TP_MARK_DAMP, hit.drum);
        }
        if (ev & TP_DET_EV_CALIBRATED) {
            s_calibrated = true;
            ESP_LOGI(TAG, "calibrated: gyro bias %.2f %.2f %.2f dps; hits on",
                     s_det.bias[0], s_det.bias[1], s_det.bias[2]);
        }
        if ((s_stats.samples & 63) == 0) {   // ~14 Hz is plenty for display/`angles`
            float a[3];
            tp_det_angles(&s_det, a);
            s_angles[0] = a[0]; s_angles[1] = a[1]; s_angles[2] = a[2];
            // Plain arithmetic, once per 64 samples: no sqrt needed.
            float ax = q.acc[0] * (1.0f / QMI_ACC_LSB_PER_G), ay = q.acc[1] * (1.0f / QMI_ACC_LSB_PER_G);
            float az = q.acc[2] * (1.0f / QMI_ACC_LSB_PER_G);
            float a2 = ax * ax + ay * ay + az * az, w2 = 0;
            for (int k = 0; k < 3; k++) {
                float w = q.gyr[k] * (1.0f / QMI_GYR_LSB_PER_DPS) - s_det.bias[k];
                w2 += w * w;
            }
            float lo = 1 - FLAT_ACC_BAND_G, hi = 1 + FLAT_ACC_BAND_G;
            s_flat_still = a2 > lo * lo && a2 < hi * hi && az * az > FLAT_MIN_Z_G * FLAT_MIN_Z_G * a2 &&
                           w2 < FLAT_MAX_DPS * FLAT_MAX_DPS;
        }
    }
}

static esp_err_t set_alarm(uint16_t poll_us)
{
    gptimer_alarm_config_t alarm = {
        .alarm_count = poll_us,
        .reload_count = 0,
        .flags.auto_reload_on_alarm = true,
    };
    return gptimer_set_alarm_action(s_timer, &alarm);
}

esp_err_t imu_start(void)
{
    ESP_RETURN_ON_ERROR(qmi_init(board_i2c_bus(), BOARD_IMU_ADDR, BOARD_I2C_HZ, s_odr), TAG, "qmi init");
    tp_det_cfg_default(&s_cfg);
    int n_saved = settings_det_apply_saved(&s_cfg);   // `det save`
    if (n_saved) {
        ESP_LOGI(TAG, "%d saved detector setting(s) applied", n_saved);
    }
    settings_apply_detector(&s_cfg);         // mode and sensitivity from the setup screen
    det_init();

    BaseType_t ok = xTaskCreatePinnedToCore(imu_task, "imu", IMU_TASK_STACK, NULL,
                                            IMU_TASK_PRIO, &s_task, IMU_TASK_CORE);
    ESP_RETURN_ON_FALSE(ok == pdPASS, ESP_ERR_NO_MEM, TAG, "task");

    gptimer_config_t tcfg = {
        .clk_src = GPTIMER_CLK_SRC_DEFAULT,
        .direction = GPTIMER_COUNT_UP,
        .resolution_hz = 1000000,
    };
    ESP_RETURN_ON_ERROR(gptimer_new_timer(&tcfg, &s_timer), TAG, "timer");
    gptimer_event_callbacks_t cbs = {.on_alarm = on_timer};
    ESP_RETURN_ON_ERROR(gptimer_register_event_callbacks(s_timer, &cbs, NULL), TAG, "cb");
    ESP_RETURN_ON_ERROR(set_alarm(s_poll_us), TAG, "alarm");
    ESP_RETURN_ON_ERROR(gptimer_enable(s_timer), TAG, "enable");
    ESP_RETURN_ON_ERROR(gptimer_start(s_timer), TAG, "start");
    ESP_LOGI(TAG, "polling every %u us on core %d; hold the stick still for 1 s to calibrate",
             s_poll_us, IMU_TASK_CORE);
    return ESP_OK;
}

void imu_get_stats(imu_stats_t *out)
{
    *out = s_stats;
    out->max_read_us = s_max_read_us;
}

uint16_t imu_take_max_read_us(void)
{
    uint16_t v = s_max_read_us;
    s_max_read_us = 0;
    return v;
}

qmi_odr_t imu_odr(void)
{
    return s_odr;
}

uint16_t imu_poll_us(void)
{
    return s_poll_us;
}

esp_err_t imu_set_poll_us(uint16_t us)
{
    if (us < 300 || us > 5000) {
        return ESP_ERR_INVALID_ARG;
    }
    s_poll_us = us;
    return set_alarm(us);
}

esp_err_t imu_set_odr(qmi_odr_t odr)
{
    ESP_RETURN_ON_ERROR(gptimer_stop(s_timer), TAG, "stop");
    esp_err_t err = qmi_set_odr(odr);
    if (err == ESP_OK) {
        s_odr = odr;
        // Poll at ~27% of the sample period (300 us at 896.8 Hz): a sample
        // must be noticed early enough to finish reading it before the next.
        uint32_t period_us = 10000000u / qmi_odr_hz_x10(odr);
        uint32_t poll = period_us * 27 / 100;
        imu_set_poll_us(poll < 300 ? 300 : (uint16_t)poll);
        s_req_reinit = true;                 // new sample period: recalibrate
    }
    gptimer_start(s_timer);
    return err;
}

void imu_set_send_hits(bool on)
{
    s_send_hits = on;
}

bool imu_send_hits(void)
{
    return s_send_hits;
}

tp_det_cfg_t *imu_det_cfg(void)
{
    return &s_cfg;
}

void imu_det_home(void)
{
    s_req_home = true;
}

void imu_det_recalibrate(void)
{
    s_req_reinit = true;
}

imu_last_hit_t imu_last_damp(void)
{
    return (imu_last_hit_t){.count = s_damp_count, .drum = s_damp_drum};
}

imu_last_hit_t imu_last_hit(void)
{
    return (imu_last_hit_t){.count = s_hit_count, .drum = s_hit_drum, .velocity = s_hit_vel};
}

int imu_det_tip_sign(void)
{
    return tp_det_tip_sign(&s_det);
}

bool imu_flat_still(void)
{
    return s_flat_still;
}

bool imu_det_calibrated(void)
{
    return s_calibrated;
}

void imu_det_angles(float out[3])
{
    out[0] = s_angles[0]; out[1] = s_angles[1]; out[2] = s_angles[2];
}

uint32_t imu_take_det_max_us(void)
{
    uint32_t v = s_det_max_us;
    s_det_max_us = 0;
    return v;
}
