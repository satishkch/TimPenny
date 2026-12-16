#include "tp_frame.h"

#include <string.h>

uint16_t tp_crc16(const uint8_t *data, size_t len, uint16_t crc)
{
    for (size_t i = 0; i < len; i++) {
        crc ^= (uint16_t)data[i] << 8;
        for (int b = 0; b < 8; b++) {
            crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x1021) : (uint16_t)(crc << 1);
        }
    }
    return crc;
}

size_t tp_frame_encode(uint8_t type, const void *payload, size_t len,
                       uint8_t *out, size_t out_cap)
{
    if (len > TP_FRAME_MAX_PAYLOAD || out_cap < len + TP_FRAME_OVERHEAD) {
        return 0;
    }
    out[0] = TP_FRAME_SYNC0;
    out[1] = TP_FRAME_SYNC1;
    out[2] = type;
    out[3] = (uint8_t)len;
    if (len) {
        memcpy(&out[4], payload, len);
    }
    uint16_t crc = tp_crc16(&out[2], len + 2, 0xFFFF);
    out[4 + len] = (uint8_t)(crc & 0xFF);
    out[5 + len] = (uint8_t)(crc >> 8);
    return len + TP_FRAME_OVERHEAD;
}
