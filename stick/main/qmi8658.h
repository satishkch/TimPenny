// Minimal QMI8658 driver: 6-DOF in SyncSample mode with the data locking
// mechanism, so polled burst reads never mix two samples.
// Register details are from the QMI8658A datasheet Rev A (Tables 21-25).
#pragma once

#include <stdint.h>

#include "driver/i2c_master.h"
#include "esp_err.h"

// gODR/aODR codes; in 6-DOF mode both run at the gyro rate.
typedef enum {
    QMI_ODR_7174HZ = 0,
    QMI_ODR_3587HZ = 1,
    QMI_ODR_1794HZ = 2,
    QMI_ODR_897HZ  = 3,
    QMI_ODR_448HZ  = 4,
} qmi_odr_t;

#define QMI_ACC_LSB_PER_G     2048   // ±16 g
#define QMI_GYR_LSB_PER_DPS   16     // ±2048 dps

typedef struct {
    uint8_t  status0;
    uint32_t ts;        // 24-bit sample counter
    int16_t  temp;
    int16_t  acc[3];
    int16_t  gyr[3];
} qmi_sample_t;

esp_err_t qmi_init(i2c_master_bus_handle_t bus, uint8_t addr, uint32_t scl_hz, qmi_odr_t odr);

// Change the output data rate (sensors are briefly disabled).
esp_err_t qmi_set_odr(qmi_odr_t odr);

// Poll for a new sample using the locking mechanism. Returns ESP_ERR_NOT_FOUND
// when no new sample is available yet (cheap 1-byte read), ESP_OK with *out
// filled when one was read intact.
esp_err_t qmi_read(qmi_sample_t *out);

// ODR in tenths of Hz, e.g. 8968 for 896.8 Hz.
uint16_t qmi_odr_hz_x10(qmi_odr_t odr);
