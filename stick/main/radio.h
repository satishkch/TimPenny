// Stick side of the ESP-NOW link (common/include/tp_proto.h).
//
// Listens for the Hub's beacon, learns its MAC, then sends HIT/DAMP/HEARTBEAT
// unicast from one link task on core 0 (the IMU task owns core 1). The send
// functions only queue, so they're safe from the IMU task and from buttons.
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

esp_err_t radio_start(void);   // after settings_init(); the side goes in every packet

// t_us: event time on this stick's clock (esp_timer, truncated to 32 bits).
void radio_send_hit(uint32_t t_us, uint8_t drum, uint8_t velocity,
                    int16_t peak_gyro_dps, uint16_t peak_acc_mg, uint8_t flags);
void radio_send_damp(uint32_t t_us, uint8_t drum);
void radio_send_home(uint32_t t_us);         // tells the Hub straight-ahead was reset

void radio_set_heartbeat_ms(uint32_t ms);    // 10..5000; default TP_HEARTBEAT_MS
uint32_t radio_heartbeat_ms(void);

typedef struct {
    bool     hub_known;
    uint8_t  hub_mac[6];
    uint32_t beacons;           // beacons heard
    uint32_t beacon_age_ms;     // since the last one (UINT32_MAX = never)
    int8_t   beacon_rssi;
    uint32_t sent;              // packets handed to ESP-NOW (first attempts)
    uint32_t tx_ok;             // delivered (MAC ACK) on some attempt
    uint32_t tx_fail;           // given up after all attempts
    uint32_t resends;           // extra attempts
    uint32_t no_hub;            // events dropped because no Hub was known
    uint32_t queue_full;        // events dropped because the queue was full
    uint32_t max_send_us;       // slowest event: queue -> ACK, since last read
} radio_stats_t;

void radio_get_stats(radio_stats_t *out);   // also resets max_send_us

// Link state for the screen: linked = the Hub's beacon was heard recently.
typedef enum { RADIO_SEARCHING = 0, RADIO_LINKED, RADIO_LOST } radio_link_t;
radio_link_t radio_link(void);

// The drum set from the Hub's latest beacon: returns the number of drums and
// fills their MIDI notes, left to right (0 = no beacon yet).
uint8_t radio_drum_set(uint8_t notes[4]);
