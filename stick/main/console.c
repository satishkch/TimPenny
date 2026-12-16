#include "console.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "board.h"
#include "driver/gpio.h"
#include "driver/usb_serial_jtag.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/stream_buffer.h"
#include "freertos/task.h"
#include "display.h"
#include "imu.h"
#include "radio.h"
#include "settings.h"
#include "ui.h"
#include "tp_proto.h"
#include "sdkconfig.h"
#include "timpenny.h"

static const char *TAG = "console";

typedef enum { MODE_TEXT, MODE_BIN, MODE_CSV } console_mode_t;

#define OUT_BUF_SIZE        16384
#define USB_TX_BUF          4096
#define USB_RX_BUF          512
#define PWR_LONG_PRESS_MS   2000
#define BOOT_HOME_MS        1000     // hold BOOT this long: straight-ahead = here
#define BUTTON_DEBOUNCE_US  300000   // the release bounces 100-160 ms after the press
#define FAKE_HIT_VELOCITY   100

static volatile console_mode_t s_mode = MODE_TEXT;
static StreamBufferHandle_t s_out;
static SemaphoreHandle_t s_out_lock;
static volatile uint32_t s_stream_drops;
static QueueHandle_t s_button_q;

// ---------------------------------------------------------------- output path

// All output goes through one stream buffer, drained by a single writer task,
// so frames from different tasks never interleave and the IMU task never
// blocks on USB. If the host isn't reading, frames are dropped and counted.
static void out_write(const void *data, size_t len)
{
    if (!s_out || len == 0) {
        return;
    }
    xSemaphoreTake(s_out_lock, portMAX_DELAY);
    if (xStreamBufferSpacesAvailable(s_out) >= len) {
        xStreamBufferSend(s_out, data, len, 0);
    } else {
        s_stream_drops++;
    }
    xSemaphoreGive(s_out_lock);
}

static void out_frame(uint8_t type, const void *payload, size_t len)
{
    uint8_t buf[TP_FRAME_MAX_PAYLOAD + TP_FRAME_OVERHEAD];
    size_t n = tp_frame_encode(type, payload, len, buf, sizeof buf);
    out_write(buf, n);
}

static void writer_task(void *arg)
{
    uint8_t buf[512];
    for (;;) {
        size_t n = xStreamBufferReceive(s_out, buf, sizeof buf, portMAX_DELAY);
        if (n) {
            usb_serial_jtag_write_bytes(buf, n, pdMS_TO_TICKS(50));
        }
    }
}

static int console_vprintf(const char *fmt, va_list ap)
{
    char line[256];
    int n = vsnprintf(line, sizeof line, fmt, ap);
    if (n <= 0) {
        return n;
    }
    size_t len = (size_t)n < sizeof line ? (size_t)n : sizeof line - 1;
    if (s_mode == MODE_BIN) {
        while (len && (line[len - 1] == '\n' || line[len - 1] == '\r')) {
            len--;
        }
        out_frame(TP_FRAME_TEXT, line, len);
    } else {
        out_write(line, len);
    }
    return n;
}

static void out_printf(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    console_vprintf(fmt, ap);
    va_end(ap);
}

// ---------------------------------------------------------------- emitters

void console_emit_sample(const tp_sample_t *s)
{
    console_mode_t m = s_mode;
    if (m == MODE_BIN) {
        out_frame(TP_FRAME_SAMPLE, s, sizeof *s);
    } else if (m == MODE_CSV) {
        char line[96];
        int n = snprintf(line, sizeof line, "S,%lu,%lu,%d,%d,%d,%d,%d,%d\n",
                         (unsigned long)s->t_us, (unsigned long)s->imu_ts,
                         s->acc[0], s->acc[1], s->acc[2], s->gyr[0], s->gyr[1], s->gyr[2]);
        out_write(line, (size_t)n);
    }
}

void console_emit_marker(uint32_t t_us, uint8_t kind, uint16_t value)
{
    console_mode_t m = s_mode;
    if (m == MODE_BIN) {
        tp_marker_t mk = {.t_us = t_us, .kind = kind, .value = value};
        out_frame(TP_FRAME_MARKER, &mk, sizeof mk);
    } else if (m == MODE_CSV) {
        out_printf("M,%lu,%u,%u\n", (unsigned long)t_us, kind, value);
    } else if (kind == TP_MARK_BUTTON) {
        out_printf("BOOT: marker\n");
    } else if (kind == TP_MARK_DAMP) {
        out_printf("damp drum %u\n", value);
    }
}

void console_emit_hit(const tp_det_hit_t *h)
{
    console_mode_t m = s_mode;
    if (m == MODE_BIN) {
        out_frame(TP_FRAME_HIT, h, sizeof *h);
    } else if (m == MODE_CSV) {
        out_printf("H,%lu,%u,%u,%u,%u,%d,%d,%d,%u\n", (unsigned long)h->t_us, h->drum, h->velocity,
                   h->swing_dps, h->impact_mg, h->roll_ddeg, h->pitch_ddeg, h->yaw_ddeg,
                   h->since_last_ms);
    } else {
        out_printf("hit drum %u vel %3u | swing %4u dps, impact %2u.%u g | roll %5.1f pitch %5.1f "
                   "yaw %5.1f | +%u ms\n", h->drum, h->velocity, h->swing_dps,
                   h->impact_mg / 1000, h->impact_mg % 1000 / 100, h->roll_ddeg / 10.0,
                   h->pitch_ddeg / 10.0, h->yaw_ddeg / 10.0, h->since_last_ms);
    }
}

// Straight-ahead = where the stick points now; tells the Hub (BOOT hold or `home`).
static void set_home(const char *why)
{
    imu_det_home();
    radio_send_home((uint32_t)esp_timer_get_time());
    ui_notify_home();
    ESP_LOGI(TAG, "%s: straight ahead is here now", why);
}

static void print_det(void)
{
    const tp_det_cfg_t *c = imu_det_cfg();
    out_printf("detector (%s):", imu_det_calibrated() ? "calibrated" : "NOT calibrated: hold still 1 s");
    for (int i = 0; tp_det_cfg_name(i); i++) {
        int v = 0;
        tp_det_cfg_get(c, tp_det_cfg_name(i), &v);
        out_printf("%s %s %d", i % 6 ? "," : "\n ", tp_det_cfg_name(i), v);
    }
    int axis = c->long_axis < 0 ? -c->long_axis : c->long_axis;
    out_printf("\n  tip end (learned from swings): %c%c\n", imu_det_tip_sign() > 0 ? '+' : '-', "?xyz"[axis]);
    const char *name;
    int v;
    out_printf("  saved (kept over power off):");
    int n = 0;
    for (; settings_det_saved(n, &name, &v); n++) {
        out_printf(" %s %d", name, v);
    }
    out_printf("%s\n", n ? "" : " nothing (all defaults)");
}

static void emit_info(void)
{
    tp_info_t info = {
        .proto_version = TP_LOG_PROTO_VERSION,
        .stick_id = settings_side(),
        .odr_hz_x10 = qmi_odr_hz_x10(imu_odr()),
        .acc_lsb_per_g = QMI_ACC_LSB_PER_G,
        .gyr_lsb_per_dps = QMI_GYR_LSB_PER_DPS,
        .poll_us = imu_poll_us(),
        .hit_thr_mg = (uint16_t)imu_det_cfg()->impact_mg,
        .refractory_ms = (uint16_t)imu_det_cfg()->refractory_ms,
    };
    strncpy(info.name, settings_device_name(), sizeof info.name);
    strncpy(info.fw, TP_FW_VERSION, sizeof info.fw);

    if (s_mode == MODE_BIN) {
        out_frame(TP_FRAME_INFO, &info, sizeof info);
    } else {
        out_printf("%s%s fw %s | ODR %u.%u Hz, poll %u us | acc %u LSB/g, gyr %u LSB/dps | "
                   "hit thr %u mg, refractory %u ms\n",
                   s_mode == MODE_CSV ? "# " : "", info.name, info.fw,
                   info.odr_hz_x10 / 10, info.odr_hz_x10 % 10, info.poll_us,
                   info.acc_lsb_per_g, info.gyr_lsb_per_dps, info.hit_thr_mg, info.refractory_ms);
    }
}

static void emit_stats(void)
{
    imu_stats_t st;
    imu_get_stats(&st);
    tp_stats_t f = {
        .t_us = (uint32_t)esp_timer_get_time(),
        .samples = st.samples,
        .dup_polls = st.dup_polls,
        .gaps = st.gaps,
        .i2c_errors = st.i2c_errors,
        .stream_drops = s_stream_drops,
        .max_read_us = imu_take_max_read_us(),
        .ts_glitches = st.ts_glitches > 0xFFFF ? 0xFFFF : (uint16_t)st.ts_glitches,
    };
    if (s_mode == MODE_BIN) {
        out_frame(TP_FRAME_STATS, &f, sizeof f);
    } else {
        out_printf("%ssamples %lu, dup polls %lu, gaps %lu, i2c errors %lu, stream drops %lu, "
                   "max read %u us, ts glitches %u\n", s_mode == MODE_CSV ? "# " : "",
                   (unsigned long)f.samples, (unsigned long)f.dup_polls, (unsigned long)f.gaps,
                   (unsigned long)f.i2c_errors, (unsigned long)f.stream_drops, f.max_read_us,
                   f.ts_glitches);
    }
}

static void emit_link(void)
{
    radio_stats_t r;
    radio_get_stats(&r);
    if (r.hub_known) {
        out_printf("hub %02x:%02x:%02x:%02x:%02x:%02x, ", r.hub_mac[0], r.hub_mac[1],
                   r.hub_mac[2], r.hub_mac[3], r.hub_mac[4], r.hub_mac[5]);
    } else {
        out_printf("no hub yet, ");
    }
    out_printf("beacons %lu (last %ld ms ago, rssi %d) | sent %lu, ok %lu, failed %lu, "
               "resends %lu, no hub %lu, queue full %lu | slowest event %lu us | hb %lu ms\n",
               (unsigned long)r.beacons,
               r.beacon_age_ms == UINT32_MAX ? -1L : (long)r.beacon_age_ms, r.beacon_rssi,
               (unsigned long)r.sent, (unsigned long)r.tx_ok, (unsigned long)r.tx_fail,
               (unsigned long)r.resends, (unsigned long)r.no_hub, (unsigned long)r.queue_full,
               (unsigned long)r.max_send_us, (unsigned long)radio_heartbeat_ms());
}

// ---------------------------------------------------------------- commands

static void handle_command(char *line)
{
    char *cmd = strtok(line, " \t");
    char *arg = strtok(NULL, " \t");
    char *arg2 = strtok(NULL, " \t");
    if (!cmd) {
        return;
    }
    long val = arg ? strtol(arg, NULL, 10) : -1;
    long val2 = arg2 ? strtol(arg2, NULL, 10) : -1;

    if (!strcmp(cmd, "bin")) {
        s_mode = MODE_BIN;
        emit_info();
    } else if (!strcmp(cmd, "csv")) {
        s_mode = MODE_CSV;
        emit_info();
        out_printf("# S,t_us,imu_ts,ax,ay,az,gx,gy,gz (raw) | M,t_us,kind,value\n");
    } else if (!strcmp(cmd, "stop")) {
        s_mode = MODE_TEXT;
        out_printf("stream stopped\n");
    } else if (!strcmp(cmd, "info")) {
        emit_info();
    } else if (!strcmp(cmd, "stats")) {
        emit_stats();
    } else if (!strcmp(cmd, "det") && arg && !strcmp(arg, "save")) {
        esp_err_t err = settings_det_save(imu_det_cfg());
        out_printf("det save: %s\n", err == ESP_OK ? "saved" : esp_err_to_name(err));
        print_det();
    } else if (!strcmp(cmd, "det") && arg && !strcmp(arg, "forget")) {
        esp_err_t err = settings_det_forget();
        out_printf("det forget: %s (defaults again after the next restart)\n",
                   err == ESP_OK ? "done" : esp_err_to_name(err));
    } else if (!strcmp(cmd, "det")) {
        if (arg && arg2) {
            if (!tp_det_cfg_set(imu_det_cfg(), arg, (int)val2)) {
                ESP_LOGW(TAG, "det: unknown name or value out of range");
            }
        }
        print_det();
    } else if (!strcmp(cmd, "thr") && arg) {         // shortcuts
        tp_det_cfg_set(imu_det_cfg(), "impact_mg", (int)val);
        print_det();
    } else if (!strcmp(cmd, "refr") && arg) {
        tp_det_cfg_set(imu_det_cfg(), "refractory_ms", (int)val);
        print_det();
    } else if (!strcmp(cmd, "side")) {
        if (arg) {
            uint8_t side = !strcmp(arg, "left") || !strcmp(arg, "l") ? TP_STICK_ID_L
                         : !strcmp(arg, "right") || !strcmp(arg, "r") ? TP_STICK_ID_R : 0xFF;
            if (settings_set_side(side) != ESP_OK) {
                ESP_LOGW(TAG, "side left|right (saved)");
            }
        }
        out_printf("side %s: this stick is %s, instrument %s\n",
                   settings_side() == TP_STICK_ID_R ? "right" : "left", settings_stick_name(),
                   settings_instrument_name(settings_instrument()));
        emit_info();
    } else if (!strcmp(cmd, "instrument")) {
        if (arg && strcmp(arg, "timpani")) {
            ESP_LOGW(TAG, "only 'timpani' so far");
        }
        out_printf("instrument %s\n", settings_instrument_name(settings_instrument()));
    } else if (!strcmp(cmd, "dettime")) {
        out_printf("slowest detector step since last asked: %lu us\n", (unsigned long)imu_take_det_max_us());
    } else if (!strcmp(cmd, "screen") && arg && !strcmp(arg, "test")) {
        display_test_no_spi = arg2 && strtok(NULL, " \t");   // "screen test 30 nospi"
        int sec = arg2 ? atoi(arg2) : 10;
        ui_stress(sec > 0 ? (uint32_t)sec : 10);
        out_printf("screen: redrawing nonstop for %d s\n", sec > 0 ? sec : 10);
    } else if (!strcmp(cmd, "screen") && arg && !strcmp(arg, "blink")) {
        int sec = arg2 ? atoi(arg2) : 10;
        ui_blink(sec > 0 ? (uint32_t)sec : 10);
        out_printf("screen: blinking white once a second for %d s\n", sec > 0 ? sec : 10);
    } else if (!strcmp(cmd, "screen")) {
        uint32_t pct, max_used, total;
        ui_mem(&pct, &max_used, &total);
        out_printf("screen: %lu frames sent, slowest frame since last asked %lu us | "
                   "LVGL memory %lu%% used, peak %lu of %lu bytes\n",
                   (unsigned long)display_refreshes(), (unsigned long)display_take_max_frame_us(),
                   (unsigned long)pct, (unsigned long)max_used, (unsigned long)total);
    } else if (!strcmp(cmd, "angles")) {
        float a[3];
        imu_det_angles(a);
        out_printf("roll %.1f pitch %.1f yaw %.1f deg (%s)\n", a[0], a[1], a[2],
                   imu_det_calibrated() ? "calibrated" : "not calibrated");
    } else if (!strcmp(cmd, "home")) {
        set_home("home");
    } else if (!strcmp(cmd, "recal")) {
        imu_det_recalibrate();
        out_printf("recalibrating: hold the stick still for 1 s\n");
    } else if (!strcmp(cmd, "odr") && (val == 897 || val == 1794 || val == 448)) {
        qmi_odr_t odr = val == 1794 ? QMI_ODR_1794HZ : val == 448 ? QMI_ODR_448HZ : QMI_ODR_897HZ;
        if (imu_set_odr(odr) != ESP_OK) {
            ESP_LOGE(TAG, "odr change failed");
        }
        emit_info();
    } else if (!strcmp(cmd, "poll") && val > 0) {
        if (imu_set_poll_us((uint16_t)val) != ESP_OK) {
            ESP_LOGE(TAG, "poll must be 300..5000 us");
        }
        emit_info();
    } else if (!strcmp(cmd, "off")) {
        board_power_off();
    } else if (!strcmp(cmd, "hit")) {
        uint8_t drum = val >= 0 && val < TP_MAX_DRUMS ? (uint8_t)val : 0;
        uint8_t vel = val2 >= 1 && val2 <= 127 ? (uint8_t)val2 : FAKE_HIT_VELOCITY;
        radio_send_hit((uint32_t)esp_timer_get_time(), drum, vel, 0, 0, TP_FLAG_FAKE_HIT);
        out_printf("hit drum %u vel %u sent\n", drum, vel);
    } else if (!strcmp(cmd, "damp")) {
        uint8_t drum = val >= 0 && val < TP_MAX_DRUMS ? (uint8_t)val : 0;
        radio_send_damp((uint32_t)esp_timer_get_time(), drum);
        out_printf("damp drum %u sent\n", drum);
    } else if (!strcmp(cmd, "hb") && val > 0) {
        radio_set_heartbeat_ms((uint32_t)val);
        out_printf("heartbeat every %lu ms\n", (unsigned long)radio_heartbeat_ms());
    } else if (!strcmp(cmd, "imuhits") && arg) {
        imu_set_send_hits(!strcmp(arg, "on"));
        out_printf("IMU hits %s the Hub\n", imu_send_hits() ? "sent to" : "not sent to");
    } else if (!strcmp(cmd, "link")) {
        emit_link();
    } else if (!strcmp(cmd, "help")) {
        out_printf("commands: bin | csv | stop | info | stats | odr <448|897|1794> | poll <us> | off |\n"
                   "          side [left|right] | instrument | det [name value|save|forget] | angles | home | recal |\n"
                   "          thr <mg> | refr <ms> | dettime | screen [test|blink <s>] |\n"
                   "          link | hit [drum] [vel] | damp [drum] | hb <ms> | imuhits on|off\n");
    } else {
        ESP_LOGW(TAG, "unknown or bad command '%s' (try help)", cmd);
    }
}

static void command_task(void *arg)
{
    char line[64];
    size_t len = 0;
    uint8_t buf[32];
    for (;;) {
        int n = usb_serial_jtag_read_bytes(buf, sizeof buf, portMAX_DELAY);
        for (int i = 0; i < n; i++) {
            char c = (char)buf[i];
            if (c == '\r' || c == '\n') {
                if (len) {
                    line[len] = '\0';
                    handle_command(line);
                    len = 0;
                }
            } else if (len < sizeof line - 1) {
                line[len++] = c;
            }
        }
    }
}

static void stats_task(void *arg)
{
    uint32_t tick = 0;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        tick++;
        if (s_mode == MODE_BIN) {
            emit_stats();
            if (tick % 5 == 0) {
                emit_info();   // lets a capture that joined late learn the scaling
            }
        } else if (s_mode == MODE_CSV && tick % 5 == 0) {
            emit_stats();
        }
    }
}

// ---------------------------------------------------------------- buttons

static void IRAM_ATTR boot_isr(void *arg)
{
    static int64_t last;
    int64_t now = esp_timer_get_time();
    if (now - last > BUTTON_DEBOUNCE_US) {
        last = now;
        uint32_t t = (uint32_t)now;
        BaseType_t woken = pdFALSE;
        xQueueSendFromISR(s_button_q, &t, &woken);
        if (woken) {
            portYIELD_FROM_ISR();
        }
    }
}

static void button_task(void *arg)
{
    bool pwr_armed = false;      // ignore the press that powered the board on
    uint32_t pwr_held_ms = 0;
    bool boot_down = false;
    uint32_t boot_held_ms = 0;
    for (;;) {
        uint32_t t;
        if (xQueueReceive(s_button_q, &t, pdMS_TO_TICKS(20)) == pdTRUE) {
            // A short BOOT press drops a marker in captures (t = press time,
            // from the ISR). `hit` sends a fake HIT to test the link.
            console_emit_marker(t, TP_MARK_BUTTON, 0);
            boot_down = true;
            boot_held_ms = 0;
        }
        if (boot_down) {
            if (gpio_get_level(BOARD_PIN_BOOT) != 0) {
                boot_down = false;                       // released before 1 s
            } else if ((boot_held_ms += 20) >= BOOT_HOME_MS) {
                boot_down = false;                       // once per hold
                set_home("BOOT held");
            }
        }
        bool pressed = gpio_get_level(BOARD_PIN_PWR) == 0;
        if (!pressed) {
            pwr_armed = true;
            pwr_held_ms = 0;
        } else if (pwr_armed) {
            pwr_held_ms += 20;
            if (pwr_held_ms >= PWR_LONG_PRESS_MS) {
                board_power_off();
                pwr_armed = false;   // still alive => on USB power
                ESP_LOGW(TAG, "still on: running from USB power");
            }
        }
    }
}

// ---------------------------------------------------------------- init

esp_err_t console_init(void)
{
    usb_serial_jtag_driver_config_t cfg = {
        .tx_buffer_size = USB_TX_BUF,
        .rx_buffer_size = USB_RX_BUF,
    };
    ESP_RETURN_ON_ERROR(usb_serial_jtag_driver_install(&cfg), TAG, "usb serial jtag");

    s_out = xStreamBufferCreate(OUT_BUF_SIZE, 1);
    s_out_lock = xSemaphoreCreateMutex();
    ESP_RETURN_ON_FALSE(s_out && s_out_lock, ESP_ERR_NO_MEM, TAG, "out buffer");
    xTaskCreatePinnedToCore(writer_task, "usb_out", 3072, NULL, 5, NULL, 0);

    esp_log_set_vprintf(console_vprintf);
    return ESP_OK;
}

esp_err_t console_start(void)
{
    s_button_q = xQueueCreate(8, sizeof(uint32_t));
    ESP_RETURN_ON_FALSE(s_button_q, ESP_ERR_NO_MEM, TAG, "button queue");
    gpio_set_intr_type(BOARD_PIN_BOOT, GPIO_INTR_NEGEDGE);
    ESP_RETURN_ON_ERROR(gpio_install_isr_service(0), TAG, "isr service");
    ESP_RETURN_ON_ERROR(gpio_isr_handler_add(BOARD_PIN_BOOT, boot_isr, NULL), TAG, "boot isr");

    xTaskCreatePinnedToCore(command_task, "cmd", 4096, NULL, 4, NULL, 0);
    xTaskCreatePinnedToCore(stats_task, "stats", 3072, NULL, 3, NULL, 0);
    xTaskCreatePinnedToCore(button_task, "buttons", 3072, NULL, 3, NULL, 0);

    out_printf("\n%s (%s) — %s, fw %s. Type 'help'.\n",
               settings_device_name(), PROJECT_TAGLINE, "hit detection + raw logging", TP_FW_VERSION);
    return ESP_OK;
}
