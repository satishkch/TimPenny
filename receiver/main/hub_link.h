// Hub side of the ESP-NOW link (common/include/tp_proto.h).
//
// Broadcasts HUB_BEACON every TP_BEACON_MS. Received packets go from the
// ESP-NOW callback through a queue to a high-priority link task, which turns
// HIT into a MIDI Note On straight away, then does the bookkeeping: duplicates
// by (stick, seq), loss from seq gaps, clock offset from heartbeats, and
// motion-to-MIDI latency per hit. Logging happens in a separate low-priority
// task so a slow debug port can never delay a note.
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "timpenny.h"
#include "tp_proto.h"

#define HUB_RECENT_HITS 5

// Sticks are tracked by radio address in TP_NUM_STICKS slots (first come,
// first served); each says which side it is (left = Tim, right = Penny).
typedef struct {
    bool     seen;              // heard at least once
    uint8_t  side;              // TP_STICK_ID_L / _R, as the stick last said
    bool     side_clash;        // another linked stick says the same side
    bool     linked;            // heard within TP_LINK_TIMEOUT_MS
    uint8_t  mac[6];
    uint32_t age_ms;            // since the last packet
    int8_t   rssi;              // of the last packet
    int8_t   rssi_min;          // weakest packet since the last reset
    uint32_t dropouts;          // times it went LOST (silent > TP_LINK_TIMEOUT_MS) and came back
    uint32_t longest_gap_ms;    // longest silence between two packets
    tp_seq_t seq;               // received / missing / duplicates / restarts
    uint32_t hits, damps;
    uint32_t home_ms_ago;       // since the player last reset straight-ahead; UINT32_MAX = never
    uint16_t stick_tx_fail;     // as reported in the stick's heartbeat
    uint16_t stick_resends;
    uint16_t battery_mv;
    bool     synced;            // clock offset known
    uint32_t rtt_us;            // round trip of the sync sample in use
    // Motion -> MIDI latency over the last hits (stick event time -> Note On
    // written to USB), in microseconds. lat_n = 0 until a synced hit arrives.
    uint16_t lat_n;
    int32_t  lat_last_us, lat_mean_us, lat_sd_us, lat_min_us, lat_max_us;
} hub_stick_view_t;

typedef struct {
    uint32_t t_ms;              // hub uptime
    uint8_t  stick, side, drum, note, velocity;   // stick = slot
    bool     fake;              // from a button/command, not the IMU
    bool     has_latency;
    int32_t  latency_us;
} hub_hit_t;

typedef struct {
    hub_stick_view_t stick[TP_NUM_STICKS];
    hub_hit_t recent[HUB_RECENT_HITS];   // newest first
    uint8_t  n_recent;
    uint32_t beacons_sent;
    uint32_t rx_queue_full;
    uint32_t rx_invalid;
    uint32_t rx_no_slot;        // packets from a third stick while two were linked
} hub_link_view_t;

const char *hub_side_name(uint8_t side);   // "Tim" / "Penny"

esp_err_t hub_link_start(void);

void hub_link_get_view(hub_link_view_t *v);
void hub_link_reset_stats(void);

// Drum set: how many drums (TP_MIN_DRUMS..TP_MAX_DRUMS) and each one's MIDI
// note (TP_NOTE_MIN..TP_NOTE_MAX), left to right. Takes effect at once (the
// next beacon tells the sticks); hub_link_save_drums() keeps it over power off.
void hub_link_set_drum_note(uint8_t drum, uint8_t note);
uint8_t hub_link_drum_note(uint8_t drum);
void hub_link_set_n_drums(uint8_t n);
uint8_t hub_link_n_drums(void);
esp_err_t hub_link_save_drums(void);         // only writes if it changed

// MIDI channel, program and safety timeout (midi_out) are loaded from NVS at
// start; call this after changing them to keep them over power off.
esp_err_t hub_link_save_midi(void);
