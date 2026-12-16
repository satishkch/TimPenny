// Host test for tp_proto.c:  cc -I common/include common/tp_proto.c common/test/test_proto.c && ./a.out
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "tp_proto.h"

int main(void)
{
    // Clock sync. Hub clock = stick clock + OFF (wrapping), one-way 400 us out, 600 us back.
    const uint32_t OFF = 0xF0000000u + 12345u;
    tp_sync_t s = {0};
    uint32_t off, rtt;
    assert(!tp_sync_offset(&s, &off, &rtt));
    uint32_t t1 = 0xFFFFFF00u;                 // hub clock about to wrap
    uint32_t t2 = t1 + 400 - OFF;              // stick receives the beacon
    uint32_t t3 = t2 + 150000;                 // stick sends a heartbeat 150 ms later
    uint32_t t4 = t3 + OFF + 600;              // hub receives it
    assert(tp_sync_add(&s, t1, t2, t3, t4));
    assert(tp_sync_offset(&s, &off, &rtt));
    assert(rtt == 1000);
    printf("offset error %d us (expected +100: path is asymmetric)\n", (int)(off - OFF));
    assert((int)(off - OFF) == 100);

    // A slower exchange doesn't replace the better one.
    assert(tp_sync_add(&s, t1, t1 + 5000 - OFF, t1 + 6000 - OFF, t1 + 9000));
    tp_sync_offset(&s, &off, &rtt);
    assert(rtt == 1000);

    // Nonsense rejected: heartbeat "received" before the beacon was sent.
    assert(!tp_sync_add(&s, 1000, 2000, 3000, 500));
    // Stale echo (beacon 10 s old) rejected.
    assert(!tp_sync_add(&s, 0, 0, 10000000, 10000000 + 500));

    // Window forgets old samples.
    tp_sync_t w = {0};
    tp_sync_add(&w, 0, 0, 0, 100);             // rtt 100
    for (int i = 0; i < TP_SYNC_WINDOW; i++) {
        tp_sync_add(&w, 0, 0, 0, 2000);        // rtt 2000
    }
    tp_sync_offset(&w, &off, &rtt);
    assert(rtt == 2000);

    // Stick-to-hub conversion of an event time.
    assert(tp_sync_to_hub(t2, OFF) == t2 + OFF);

    // Sequence tracking (t = sender clock, 1 ms per packet here).
    tp_seq_t q = {0};
    assert(tp_seq_feed(&q, 65534, 1000) == TP_SEQ_NEW);
    assert(tp_seq_feed(&q, 65535, 2000) == TP_SEQ_NEW);
    assert(tp_seq_feed(&q, 65535, 2000) == TP_SEQ_DUP);     // resend: same seq and time
    assert(tp_seq_feed(&q, 2, 5000) == TP_SEQ_NEW);         // wraps; 0 and 1 lost
    assert(q.missing == 2 && q.received == 3 && q.duplicates == 1);
    assert(tp_seq_feed(&q, 1, 4000) == TP_SEQ_DUP);         // late arrival counts as dup
    assert(tp_seq_feed(&q, 30000, 6000) == TP_SEQ_NEW);     // big forward jump = loss
    assert(q.missing == 2 + 29997);
    tp_seq_t r = {0};
    tp_seq_feed(&r, 5000, 90000000);
    assert(tp_seq_feed(&r, 0, 300000) == TP_SEQ_NEW && r.restarts == 1);   // stick rebooted
    assert(tp_seq_feed(&r, 1, 800000) == TP_SEQ_NEW && r.missing == 0);
    // A quick reboot: seq only 3 behind, but the clock jumped back 20 s.
    tp_seq_t k = {0};
    for (uint16_t i = 0; i < 40; i++) {
        tp_seq_feed(&k, i, 20000000 + i * 500000u);
    }
    assert(tp_seq_feed(&k, 36, 400000) == TP_SEQ_NEW && k.restarts == 1 && k.duplicates == 0);
    assert(tp_seq_feed(&k, 37, 900000) == TP_SEQ_NEW);
    // An event stamped a few ms before the previous heartbeat is not a restart.
    assert(tp_seq_feed(&k, 38, 897000) == TP_SEQ_NEW && k.restarts == 1);
    // The 32-bit clock wraps after ~71 min: forward across the wrap is fine.
    tp_seq_t w2 = {0};
    tp_seq_feed(&w2, 10, 0xFFFFF000u);
    assert(tp_seq_feed(&w2, 11, 0x00001000u) == TP_SEQ_NEW && w2.restarts == 0);

    assert(sizeof(tp_pkt_t) == 33);
    // Drum set in the beacon.
    tp_pkt_t b = {0};
    const uint8_t nt[4] = {43, 48, 50, 52};
    tp_beacon_set_drums(&b, 3, nt);
    uint8_t got[4];
    assert(tp_beacon_drums(&b, got) == 3 && !memcmp(got, nt, 4));
    char nb[6];
    assert(!strcmp(tp_note_name(43, nb), "G2") && !strcmp(tp_note_name(61, nb), "C#4"));
    printf("beacon drum set ok\n");

    // Battery curve.
    assert(tp_battery_percent(0) == 0 && tp_battery_percent(3200) == 0);
    assert(tp_battery_percent(4200) == 100 && tp_battery_percent(3870) == 60);
    assert(tp_battery_percent(3950) > 60 && tp_battery_percent(3950) < 80);

    printf("tp_proto: all tests pass\n");
    return 0;
}
