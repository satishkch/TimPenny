// MIDI output for the Hub. Implements the mapping in docs/how-it-works.md (The Hub, MIDI):
//
//   - pitched GM timpani: Program Change 47 on connect, note number = drum pitch
//   - Note On per hit; NO automatic short Note Off (it would choke the ring)
//   - Note Off only on damp, or after a long safety timeout (default 8 s)
//
// Safe to call from any task.
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

typedef struct {
    uint32_t note_ons;
    uint32_t note_offs;
    uint32_t timeouts;      // Note Offs sent by the safety timeout
    uint32_t dropped;       // messages not sent because USB wasn't mounted
    uint32_t blocked;       // messages lost because no host app was reading MIDI
} midi_out_stats_t;

esp_err_t midi_out_init(void);

// Call from the USB mount callback: sends Program Change once the host is ready.
void midi_out_on_mount(bool mounted);

void midi_out_note_on(uint8_t note, uint8_t velocity);
void midi_out_note_off(uint8_t note);
void midi_out_all_off(void);

void midi_out_set_channel(uint8_t channel_1_16);
uint8_t midi_out_channel(void);
void midi_out_set_program(uint8_t program);
uint8_t midi_out_program(void);
void midi_out_set_timeout_ms(uint32_t ms);
uint32_t midi_out_timeout_ms(void);

void midi_out_get_stats(midi_out_stats_t *out);
