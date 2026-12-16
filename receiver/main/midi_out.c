#include "midi_out.h"

#include "esp_check.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "hub_usb.h"
#include "timpenny.h"
#include "tusb.h"

static const char *TAG = "midi";

#define MIDI_NOTE_OFF       0x80
#define MIDI_NOTE_ON        0x90
#define MIDI_PROGRAM_CHANGE 0xC0
#define MIDI_CC             0xB0
#define CC_ALL_NOTES_OFF    123
#define CABLE               0

static SemaphoreHandle_t s_lock;
static uint8_t s_channel = TP_DEFAULT_MIDI_CHANNEL - 1;   // 0-15 on the wire
static uint8_t s_program = TP_GM_PROGRAM_TIMPANI;
static uint32_t s_timeout_ms = 8000;
static int64_t s_on_since[128];      // 0 = not sounding
static midi_out_stats_t s_stats;
static volatile bool s_send_program;
static int64_t s_last_send_us;       // last message the FIFO accepted

#define PROGRAM_RESEND_IDLE_US (2 * 1000 * 1000)

// One channel message as one USB-MIDI packet, so it goes out whole or not at
// all. (A byte-stream write can queue half a message when the FIFO is full.)
static bool write_packet(const uint8_t *msg, uint32_t len)
{
    uint8_t packet[4] = {(CABLE << 4) | (msg[0] >> 4), msg[0], msg[1], len > 2 ? msg[2] : 0};
    return tud_midi_packet_write(packet);
}

// macOS only reads the Hub's MIDI endpoint while some app has the port open.
// Otherwise the TX FIFO fills, writes fail ("blocked"), and whatever was sent
// meanwhile, including the Program Change at mount, never reaches an app.
// So a Note On after >= 2 s of silence carries the Program Change in front of
// it (same USB frame, no added latency worth measuring): an app that opened
// the port during a pause gets the timpani program with the first hit.
static bool send(const uint8_t *msg, uint32_t len)
{
    if (!hub_usb_mounted() || !tud_midi_mounted()) {
        s_stats.dropped++;
        return false;
    }
    int64_t now = esp_timer_get_time();
    if ((msg[0] & 0xF0) == MIDI_NOTE_ON && now - s_last_send_us >= PROGRAM_RESEND_IDLE_US) {
        uint8_t pc[2] = {MIDI_PROGRAM_CHANGE | s_channel, s_program};
        write_packet(pc, sizeof pc);
    }
    if (!write_packet(msg, len)) {
        s_stats.blocked++;
        return false;
    }
    s_last_send_us = now;
    return true;
}

static void send_program_locked(void)
{
    uint8_t msg[2] = {MIDI_PROGRAM_CHANGE | s_channel, s_program};
    if (send(msg, sizeof msg)) {
        ESP_LOGI(TAG, "program change %u on channel %u", s_program, s_channel + 1);
    }
}

void midi_out_note_on(uint8_t note, uint8_t velocity)
{
    if (note > 127) {
        return;
    }
    velocity = velocity < 1 ? 1 : velocity > 127 ? 127 : velocity;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    uint8_t msg[3] = {MIDI_NOTE_ON | s_channel, note, velocity};
    if (send(msg, sizeof msg)) {
        s_stats.note_ons++;
        s_on_since[note] = esp_timer_get_time();
    }
    xSemaphoreGive(s_lock);
}

static void note_off_locked(uint8_t note)
{
    uint8_t msg[3] = {MIDI_NOTE_OFF | s_channel, note, 0};
    if (send(msg, sizeof msg)) {
        s_stats.note_offs++;
    }
    s_on_since[note] = 0;
}

void midi_out_note_off(uint8_t note)
{
    if (note > 127) {
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    note_off_locked(note);
    xSemaphoreGive(s_lock);
}

void midi_out_all_off(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int n = 0; n < 128; n++) {
        if (s_on_since[n]) {
            note_off_locked((uint8_t)n);
        }
    }
    uint8_t msg[3] = {MIDI_CC | s_channel, CC_ALL_NOTES_OFF, 0};
    send(msg, sizeof msg);
    xSemaphoreGive(s_lock);
}

// Housekeeping: drain MIDI coming from the host (it must be read or the host
// side can stall), send Program Change after mount, and run the safety timeout.
static void midi_task(void *arg)
{
    uint8_t packet[4];
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(20));
        while (tud_midi_mounted() && tud_midi_available()) {
            tud_midi_packet_read(packet);
        }

        xSemaphoreTake(s_lock, portMAX_DELAY);
        if (s_send_program && tud_midi_mounted()) {
            s_send_program = false;
            send_program_locked();
        }
        int64_t now = esp_timer_get_time();
        for (int n = 0; n < 128; n++) {
            if (s_on_since[n] && now - s_on_since[n] >= (int64_t)s_timeout_ms * 1000) {
                note_off_locked((uint8_t)n);
                s_stats.timeouts++;
            }
        }
        xSemaphoreGive(s_lock);
    }
}

esp_err_t midi_out_init(void)
{
    s_lock = xSemaphoreCreateMutex();
    ESP_RETURN_ON_FALSE(s_lock, ESP_ERR_NO_MEM, TAG, "mutex");
    BaseType_t ok = xTaskCreatePinnedToCore(midi_task, "midi", 3072, NULL, 5, NULL, 1);
    ESP_RETURN_ON_FALSE(ok == pdPASS, ESP_ERR_NO_MEM, TAG, "task");
    return ESP_OK;
}

void midi_out_on_mount(bool mounted)
{
    // Runs in the TinyUSB task: just flag it, the MIDI task sends it.
    s_send_program = mounted;
    if (!mounted) {
        for (int n = 0; n < 128; n++) {
            s_on_since[n] = 0;
        }
    }
}

void midi_out_set_channel(uint8_t channel_1_16)
{
    if (channel_1_16 < 1 || channel_1_16 > 16) {
        return;
    }
    midi_out_all_off();
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_channel = channel_1_16 - 1;
    send_program_locked();
    xSemaphoreGive(s_lock);
}

uint8_t midi_out_channel(void)
{
    return s_channel + 1;
}

void midi_out_set_program(uint8_t program)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_program = program & 0x7F;
    send_program_locked();
    xSemaphoreGive(s_lock);
}

uint8_t midi_out_program(void)
{
    return s_program;
}

void midi_out_set_timeout_ms(uint32_t ms)
{
    s_timeout_ms = ms;
}

uint32_t midi_out_timeout_ms(void)
{
    return s_timeout_ms;
}

void midi_out_get_stats(midi_out_stats_t *out)
{
    *out = s_stats;
}
