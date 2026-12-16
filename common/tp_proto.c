#include "tp_proto.h"

#include <stdio.h>
#include <string.h>

// A heartbeat echoes a beacon at most one heartbeat period old; allow slack.
#define SYNC_MAX_ECHO_AGE_US (3u * TP_HEARTBEAT_MS * 1000u)
#define SYNC_MAX_RTT_US      (100u * 1000u)

bool tp_sync_add(tp_sync_t *s, uint32_t t1, uint32_t t2, uint32_t t3, uint32_t t4)
{
    // Same-clock differences only, so wraparound and the unknown offset cancel.
    uint32_t hub_span = t4 - t1;      // hub: beacon out -> heartbeat in
    uint32_t stick_span = t3 - t2;    // stick: beacon in -> heartbeat out
    if ((int32_t)hub_span < 0 || (int32_t)stick_span < 0 || stick_span > hub_span) {
        return false;
    }
    uint32_t rtt = hub_span - stick_span;
    if (rtt > SYNC_MAX_RTT_US || stick_span > SYNC_MAX_ECHO_AGE_US) {
        return false;
    }
    // t2 = t1 + d_out - offset; assume d_out = rtt / 2.
    uint32_t offset = t1 - t2 + rtt / 2;

    s->offset[s->next] = offset;
    s->rtt[s->next] = rtt;
    s->next = (uint8_t)((s->next + 1) % TP_SYNC_WINDOW);
    if (s->n < TP_SYNC_WINDOW) {
        s->n++;
    }
    return true;
}

bool tp_sync_offset(const tp_sync_t *s, uint32_t *offset, uint32_t *rtt)
{
    if (!s->n) {
        return false;
    }
    int best = 0;
    for (int i = 1; i < s->n; i++) {
        if (s->rtt[i] < s->rtt[best]) {
            best = i;
        }
    }
    *offset = s->offset[best];
    if (rtt) {
        *rtt = s->rtt[best];
    }
    return true;
}

// Resends of a seq arrive within a few ms of the original, so anything a
// little behind the newest seq is a duplicate; far behind means a reboot.
#define SEQ_RESTART_BACK 64
#define CLOCK_RESTART_BACK_US 500000    // event times can be a few ms behind a heartbeat's

tp_seq_result_t tp_seq_feed(tp_seq_t *s, uint16_t seq, uint32_t t_us)
{
    if (!s->started) {
        s->started = true;
        s->last = seq;
        s->last_t_us = t_us;
        s->received++;
        return TP_SEQ_NEW;
    }
    int16_t step = (int16_t)(uint16_t)(seq - s->last);
    bool clock_back = (int32_t)(t_us - s->last_t_us) < -CLOCK_RESTART_BACK_US;
    if (step > 0 && !clock_back) {
        s->missing += (uint32_t)(step - 1);
        s->last = seq;
        s->last_t_us = t_us;
        s->received++;
        return TP_SEQ_NEW;
    }
    if (step > -SEQ_RESTART_BACK && !clock_back) {
        s->duplicates++;
        return TP_SEQ_DUP;
    }
    s->restarts++;
    s->last = seq;
    s->last_t_us = t_us;
    s->received++;
    return TP_SEQ_NEW;
}

const char *tp_note_name(uint8_t note, char buf[6])
{
    static const char *names[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    snprintf(buf, 6, "%s%d", names[note % 12], note / 12 - 1);
    return buf;
}

uint8_t tp_battery_percent(uint16_t mv)
{
    // Typical 1-cell Li-ion resting curve (mV at 100, 90, ... 0 %).
    static const uint16_t curve[] = {4180, 4060, 3980, 3920, 3870, 3820, 3790, 3770, 3740, 3680, 3300};
    if (mv >= curve[0]) {
        return 100;
    }
    for (int i = 1; i < (int)(sizeof curve / sizeof curve[0]); i++) {
        if (mv >= curve[i]) {
            return (uint8_t)(100 - i * 10 + 10 * (mv - curve[i]) / (curve[i - 1] - curve[i]));
        }
    }
    return 0;
}
