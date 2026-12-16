#include "qmi8658.h"

#include "esp_check.h"
#include "esp_rom_sys.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "qmi8658";

#define REG_WHO_AM_I    0x00   // reads 0x05
#define REG_REVISION    0x01
#define REG_CTRL1       0x02
#define REG_CTRL2       0x03   // aST | aFS<6:4> | aODR<3:0>
#define REG_CTRL3       0x04   // gST | gFS<6:4> | gODR<3:0>
#define REG_CTRL5       0x06   // low-pass filters
#define REG_CTRL7       0x08   // sensor enables
#define REG_CTRL8       0x09
#define REG_CTRL9       0x0A   // command register (CTRL9 protocol)
#define REG_CAL1_L      0x0B
#define REG_STATUSINT   0x2D   // bit0 Avail, bit1 Locked, bit7 CmdDone
#define REG_STATUS0     0x2E   // start of the burst: STATUS0, STATUS1, TS[3], TEMP[2], A[6], G[6]
#define REG_RST_RESULT  0x4D   // reads 0x80 when a soft reset has finished
#define REG_RESET       0x60

#define WHO_AM_I_VALUE  0x05
#define RESET_CMD       0xB0
#define RESET_DONE      0x80

#define CTRL1_ADDR_AI   (1u << 6)   // auto-increment for burst reads; BE=0 -> little-endian
#define AFS_16G         (3u << 4)
#define GFS_2048DPS     (7u << 4)
#define CTRL7_AEN       (1u << 0)
#define CTRL7_GEN       (1u << 1)
#define CTRL7_SYNC      (1u << 7)   // SyncSample: enables the data locking mechanism
#define CTRL8_HS_POLL   (1u << 7)   // CTRL9 handshake via STATUSINT.bit7, not INT1
#define CMD_ACK         0x00
#define CMD_AHB_CLOCK_GATING 0x12
#define STATUSINT_AVAIL  (1u << 0)
#define STATUSINT_LOCKED (1u << 1)
#define STATUSINT_CMDDONE (1u << 7)
#define DATA_LOCK_DELAY_US 12       // datasheet Table 40: 6 us at 896.8 Hz, 12 us worst case

#define BURST_LEN       19

static i2c_master_dev_handle_t s_dev;

static esp_err_t wr(uint8_t reg, uint8_t val)
{
    uint8_t buf[2] = {reg, val};
    return i2c_master_transmit(s_dev, buf, sizeof buf, 50);
}

static esp_err_t rd(uint8_t reg, uint8_t *buf, size_t len)
{
    return i2c_master_transmit_receive(s_dev, &reg, 1, buf, len, 50);
}

// CTRL9 protocol (datasheet 5.10): write command, wait for CmdDone, acknowledge.
static esp_err_t ctrl9(uint8_t cmd)
{
    ESP_RETURN_ON_ERROR(wr(REG_CTRL9, cmd), TAG, "ctrl9 cmd");
    uint8_t st = 0;
    for (int i = 0; i < 50 && !(st & STATUSINT_CMDDONE); i++) {
        vTaskDelay(pdMS_TO_TICKS(1));
        rd(REG_STATUSINT, &st, 1);
    }
    ESP_RETURN_ON_FALSE(st & STATUSINT_CMDDONE, ESP_ERR_TIMEOUT, TAG, "ctrl9 0x%02X: no CmdDone", cmd);
    return wr(REG_CTRL9, CMD_ACK);
}

uint16_t qmi_odr_hz_x10(qmi_odr_t odr)
{
    // 7174.4 Hz / 2^code
    return (uint16_t)(71744u >> (unsigned)odr);
}

esp_err_t qmi_set_odr(qmi_odr_t odr)
{
    ESP_RETURN_ON_ERROR(wr(REG_CTRL7, 0), TAG, "disable");
    ESP_RETURN_ON_ERROR(wr(REG_CTRL2, AFS_16G | (uint8_t)odr), TAG, "ctrl2");
    ESP_RETURN_ON_ERROR(wr(REG_CTRL3, GFS_2048DPS | (uint8_t)odr), TAG, "ctrl3");
    ESP_RETURN_ON_ERROR(wr(REG_CTRL5, 0x00), TAG, "ctrl5");  // LPFs off: keep impacts sharp
    ESP_RETURN_ON_ERROR(wr(REG_CTRL7, CTRL7_SYNC | CTRL7_AEN | CTRL7_GEN), TAG, "enable");
    vTaskDelay(pdMS_TO_TICKS(80));   // gyro start-up settling
    ESP_LOGI(TAG, "6-DOF on: ±16 g, ±2048 dps, ODR %u.%u Hz",
             qmi_odr_hz_x10(odr) / 10, qmi_odr_hz_x10(odr) % 10);
    return ESP_OK;
}

esp_err_t qmi_init(i2c_master_bus_handle_t bus, uint8_t addr, uint32_t scl_hz, qmi_odr_t odr)
{
    i2c_device_config_t cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = addr,
        .scl_speed_hz = scl_hz,
    };
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(bus, &cfg, &s_dev), TAG, "add device");

    uint8_t id[2] = {0};
    ESP_RETURN_ON_ERROR(rd(REG_WHO_AM_I, id, 1), TAG, "no answer at 0x%02X", addr);
    ESP_RETURN_ON_FALSE(id[0] == WHO_AM_I_VALUE, ESP_ERR_NOT_FOUND, TAG,
                        "WHO_AM_I = 0x%02X, expected 0x05", id[0]);

    ESP_RETURN_ON_ERROR(wr(REG_RESET, RESET_CMD), TAG, "reset");
    uint8_t done = 0;
    for (int i = 0; i < 20 && done != RESET_DONE; i++) {
        vTaskDelay(pdMS_TO_TICKS(5));
        rd(REG_RST_RESULT, &done, 1);
    }
    if (done != RESET_DONE) {
        ESP_LOGW(TAG, "reset-done flag not seen (0x%02X); continuing", done);
    }

    ESP_RETURN_ON_ERROR(wr(REG_CTRL1, CTRL1_ADDR_AI), TAG, "ctrl1");
    ESP_RETURN_ON_ERROR(wr(REG_CTRL8, CTRL8_HS_POLL), TAG, "ctrl8");

    // Locking mechanism (datasheet 13): over I2C, internal AHB clock gating must be
    // disabled or a burst read can still mix two consecutive samples.
    ESP_RETURN_ON_ERROR(wr(REG_CAL1_L, 0x01), TAG, "cal1");
    ESP_RETURN_ON_ERROR(ctrl9(CMD_AHB_CLOCK_GATING), TAG, "ahb clock gating");
    rd(REG_REVISION, &id[1], 1);
    ESP_LOGI(TAG, "found QMI8658 (rev 0x%02X) at 0x%02X, I2C %lu kHz",
             id[1], addr, (unsigned long)(scl_hz / 1000));
    return qmi_set_odr(odr);
}

esp_err_t qmi_read(qmi_sample_t *out)
{
    // Reading STATUSINT while a new sample is available locks that sample;
    // the burst below then reads it intact, and reading GZ_H releases the lock.
    uint8_t st = 0;
    esp_err_t err = rd(REG_STATUSINT, &st, 1);
    if (err != ESP_OK) {
        return err;
    }
    if (!(st & STATUSINT_AVAIL)) {
        return ESP_ERR_NOT_FOUND;
    }
    if (!(st & STATUSINT_LOCKED)) {
        esp_rom_delay_us(DATA_LOCK_DELAY_US);
    }

    uint8_t b[BURST_LEN];
    err = rd(REG_STATUS0, b, sizeof b);
    if (err != ESP_OK) {
        return err;
    }
    out->status0 = b[0];
    out->ts = (uint32_t)b[2] | ((uint32_t)b[3] << 8) | ((uint32_t)b[4] << 16);
    out->temp = (int16_t)(b[5] | (b[6] << 8));
    for (int i = 0; i < 3; i++) {
        out->acc[i] = (int16_t)(b[7 + 2 * i] | (b[8 + 2 * i] << 8));
        out->gyr[i] = (int16_t)(b[13 + 2 * i] | (b[14 + 2 * i] << 8));
    }
    return ESP_OK;
}
