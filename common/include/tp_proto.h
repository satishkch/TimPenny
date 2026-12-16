// TimPenny radio protocol: one packed packet over ESP-NOW (docs/design.md, Protocol).
//
//   Hub   --HUB_BEACON (broadcast, every TP_BEACON_MS)-->  sticks
//   stick --HIT / DAMP / HEARTBEAT (unicast to the Hub's MAC)--> Hub
//
// Sticks learn the Hub's MAC from the beacon and then send unicast, which gets
// MAC-layer ACKs and retries. A HIT or DAMP whose send still fails is resent,
// up to TP_MAX_ATTEMPTS in all, with the same seq; the Hub drops duplicates
// by (stick_id, seq).
//
// Clock sync (NTP style): each HEARTBEAT echoes the latest beacon's hub time
// (t1) and the stick time it arrived (t2); the heartbeat itself carries its
// send time (t3) and the Hub notes when it arrived (t4). See tp_sync_*.
#pragma once

#include <stdbool.h>
#include <stdint.h>

#define TP_PROTO_MAGIC     0x5054      // "TP"
#define TP_PROTO_VERSION   1

// Fixed Wi-Fi channel, no AP. Both firmwares use this one value.
// 11 measured best in testing (150 hits each): 0 sends over 4 ms,
// vs 15 on channel 1 and 39 on channel 6 (a strong 40 MHz network on 8).
#define TP_WIFI_CHANNEL    11

#define TP_BEACON_MS       200
#define TP_HEARTBEAT_MS    500
#define TP_MAX_ATTEMPTS    3
#define TP_LINK_TIMEOUT_MS 2000         // no packets for this long = link down

#define TP_STICK_ID_HUB    0xFF
#define TP_NUM_STICKS      2

typedef enum {
    TP_EV_HIT = 1,
    TP_EV_DAMP = 2,
    TP_EV_DRUM_SELECT = 3,
    TP_EV_HEARTBEAT = 4,
    TP_EV_BATTERY = 5,
    TP_EV_HUB_BEACON = 6,
    TP_EV_HOME = 7,                     // the player reset this stick's straight-ahead (BOOT held 1 s)
} tp_event_t;

// flags
#define TP_FLAG_FAKE_HIT   0x01         // HIT from a button or command, not the IMU

typedef struct __attribute__((packed)) {
    uint16_t magic;           // TP_PROTO_MAGIC
    uint8_t  version;         // TP_PROTO_VERSION
    uint8_t  type;            // tp_event_t
    uint8_t  stick_id;        // TP_STICK_ID_L / _R, or TP_STICK_ID_HUB
    uint8_t  attempt;         // 0 = first send; resends of the same seq count up
    uint16_t seq;             // per sender, shared by all event types
    uint32_t t_us;            // sender clock: event time (HIT, DAMP), else send time
    uint8_t  drum;            // drum index (HIT, DAMP, DRUM_SELECT)
    uint8_t  velocity;        // 1-127 (HIT)
    uint8_t  flags;           // TP_FLAG_*
    int16_t  peak_gyro_dps;   // debugging (HIT)
    uint16_t peak_acc_mg;     // debugging (HIT)
    uint16_t battery_mv;      // 0 = unknown
    uint32_t echo_hub_t_us;   // HEARTBEAT: t1 of the latest beacon (0 = none yet)
    uint32_t echo_rx_t_us;    // HEARTBEAT: t2, stick clock when that beacon arrived
    uint16_t tx_fail;         // HEARTBEAT: packets given up after TP_MAX_ATTEMPTS
    uint16_t tx_resends;      // HEARTBEAT: extra attempts made
} tp_pkt_t;

_Static_assert(sizeof(tp_pkt_t) == 33, "tp_pkt_t layout changed: bump TP_PROTO_VERSION");

// HUB_BEACON also carries the drum set: `drum` = number of drums, and the
// notes (MIDI, left to right) in the bytes of echo_hub_t_us, which only
// heartbeats use. Same packet layout, so no version bump.
static inline void tp_beacon_set_drums(tp_pkt_t *p, uint8_t n, const uint8_t notes[4])
{
    p->drum = n;
    p->echo_hub_t_us = (uint32_t)notes[0] | (uint32_t)notes[1] << 8 |
                       (uint32_t)notes[2] << 16 | (uint32_t)notes[3] << 24;
}

// Returns the number of drums (0 = an older Hub that doesn't send them).
static inline uint8_t tp_beacon_drums(const tp_pkt_t *p, uint8_t notes[4])
{
    for (int i = 0; i < 4; i++) {
        notes[i] = (uint8_t)(p->echo_hub_t_us >> (8 * i));
    }
    return p->drum;
}

// Rough charge of a 1-cell Li-ion from its voltage at light load, 0-100 %
// (0 mV = unknown -> 0). Both screens use it, so they agree.
uint8_t tp_battery_percent(uint16_t mv);

// MIDI note -> "C#3" (middle C = C4 = 60). buf needs 5 bytes.
const char *tp_note_name(uint8_t note, char buf[6]);

static inline bool tp_pkt_valid(const tp_pkt_t *p, int len)
{
    return len == (int)sizeof *p && p->magic == TP_PROTO_MAGIC && p->version == TP_PROTO_VERSION;
}

// ------------------------------------------------------------ clock sync
// offset = hub clock - stick clock (mod 2^32). Keep the sample with the lowest
// round trip among the last TP_SYNC_WINDOW heartbeats: a low round trip means
// little queueing, so its offset is the most accurate.

#define TP_SYNC_WINDOW 8

typedef struct {
    uint32_t offset[TP_SYNC_WINDOW];
    uint32_t rtt[TP_SYNC_WINDOW];
    uint8_t n, next;
} tp_sync_t;

// Add one exchange: t1 beacon sent (hub), t2 beacon received (stick),
// t3 heartbeat sent (stick), t4 heartbeat received (hub). Returns false for
// nonsense (negative round trip, or the beacon is too old to trust).
bool tp_sync_add(tp_sync_t *s, uint32_t t1, uint32_t t2, uint32_t t3, uint32_t t4);

// Best offset so far; false until at least one sample.
bool tp_sync_offset(const tp_sync_t *s, uint32_t *offset, uint32_t *rtt);

// Stick time -> hub time.
static inline uint32_t tp_sync_to_hub(uint32_t stick_t, uint32_t offset)
{
    return stick_t + offset;
}

// ------------------------------------------------------------ sequence tracking

typedef struct {
    bool     started;
    uint16_t last;            // highest seq seen
    uint32_t last_t_us;       // sender's clock in that packet
    uint32_t received;        // unique packets
    uint32_t missing;         // seq numbers skipped
    uint32_t duplicates;      // resends that arrived after the original
    uint32_t restarts;        // sender rebooted (its clock or seq jumped far back)
} tp_seq_t;

typedef enum { TP_SEQ_NEW, TP_SEQ_DUP } tp_seq_result_t;

// t_us = the packet's t_us (sender clock). A resend repeats seq and t_us; a
// rebooted sender's clock jumps back, which is how a quick reboot (seq still
// close to the old one) is told apart from a resend.
tp_seq_result_t tp_seq_feed(tp_seq_t *s, uint16_t seq, uint32_t t_us);
