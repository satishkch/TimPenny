#include "hub_console.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "hub_display.h"
#include "hub_link.h"
#include "hub_power.h"
#include "driver/gpio.h"
#include "hub_usb.h"
#include "midi_out.h"
#include "timpenny.h"

static const char *TAG = "console";

#define CMD_LINE_MAX 64

typedef struct {
    char text[CMD_LINE_MAX];
} line_t;

static QueueHandle_t s_lines;
static char s_partial[CMD_LINE_MAX];
static size_t s_partial_len;

static esp_timer_handle_t s_test_timer;
static bool s_test_on;

void hub_console_feed(const char *data, size_t len)
{
    for (size_t i = 0; i < len; i++) {
        char c = data[i];
        if (c == '\r' || c == '\n') {
            if (s_partial_len) {
                line_t l = {0};
                memcpy(l.text, s_partial, s_partial_len);
                xQueueSend(s_lines, &l, 0);
                s_partial_len = 0;
            }
        } else if (s_partial_len < CMD_LINE_MAX - 1) {
            s_partial[s_partial_len++] = c;
        }
    }
}

static void test_tick(void *arg)
{
    static unsigned n;
    uint8_t note = hub_link_drum_note(n++ % hub_link_n_drums());
    midi_out_note_on(note, 100);
    ESP_LOGI(TAG, "test note %u%s", note, hub_usb_mounted() ? "" : " (USB not mounted, dropped)");
}

void hub_test_notes_enable(bool on)
{
    s_test_on = on;
    if (on) {
        esp_timer_start_periodic(s_test_timer, 1000 * 1000);
    } else {
        esp_timer_stop(s_test_timer);
    }
}

bool hub_test_notes_enabled(void)
{
    return s_test_on;
}

static const char *reset_name(esp_reset_reason_t r)
{
    switch (r) {
    case ESP_RST_POWERON:   return "power on";
    case ESP_RST_SW:        return "restart command";
    case ESP_RST_PANIC:     return "CRASH (panic)";
    case ESP_RST_INT_WDT:   return "CRASH (interrupt watchdog)";
    case ESP_RST_TASK_WDT:  return "CRASH (task watchdog)";
    case ESP_RST_WDT:       return "CRASH (watchdog)";
    case ESP_RST_BROWNOUT:  return "brownout";
    case ESP_RST_USB:       return "USB";
    default:                return "other";
    }
}

static void print_stats(void)
{
    midi_out_stats_t st;
    midi_out_get_stats(&st);
    printf("usb %s | channel %u | note on %lu, note off %lu (timeout %lu), dropped %lu, blocked %lu | "
           "test notes %s | safety timeout %lu ms | up %llu s | last reset: %s\n",
           hub_usb_mounted() ? "mounted" : "not mounted", midi_out_channel(),
           (unsigned long)st.note_ons, (unsigned long)st.note_offs, (unsigned long)st.timeouts,
           (unsigned long)st.dropped, (unsigned long)st.blocked, s_test_on ? "on" : "off",
           (unsigned long)midi_out_timeout_ms(), esp_timer_get_time() / 1000000,
           reset_name(esp_reset_reason()));
}

static void print_link(void)
{
    hub_link_view_t v;
    hub_link_get_view(&v);
    printf("beacons sent %lu | rx queue full %lu, invalid %lu, third stick %lu\n", (unsigned long)v.beacons_sent,
           (unsigned long)v.rx_queue_full, (unsigned long)v.rx_invalid, (unsigned long)v.rx_no_slot);
    for (int i = 0; i < TP_NUM_STICKS; i++) {
        const hub_stick_view_t *s = &v.stick[i];
        if (!s->seen) {
            printf("slot %d: not heard yet\n", i + 1);
            continue;
        }
        uint32_t total = s->seq.received + s->seq.missing;
        printf("%-5s %s, last %lu ms ago, rssi %d | received %lu, missing %lu (%.2f%%), dups %lu, "
               "restarts %lu | hits %lu, damps %lu | stick: failed %u, resends %u",
               hub_side_name(s->side), s->linked ? "linked" : "LOST", (unsigned long)s->age_ms, s->rssi,
               (unsigned long)s->seq.received, (unsigned long)s->seq.missing,
               total ? 100.0 * s->seq.missing / total : 0.0, (unsigned long)s->seq.duplicates,
               (unsigned long)s->seq.restarts, (unsigned long)s->hits, (unsigned long)s->damps,
               s->stick_tx_fail, s->stick_resends);
        if (s->synced) {
            printf(" | sync rtt %lu us", (unsigned long)s->rtt_us);
        }
        if (s->battery_mv) {
            printf(" | battery %u mV (%u%%)", s->battery_mv, tp_battery_percent(s->battery_mv));
        }
        printf("\n      %02x:%02x:%02x:%02x:%02x:%02x%s | weakest rssi %d | dropouts %lu | longest silence %lu ms\n", s->mac[0], s->mac[1],
               s->mac[2], s->mac[3], s->mac[4], s->mac[5], s->side_clash ? " SAME SIDE AS THE OTHER" : "",
               s->rssi_min,
               (unsigned long)s->dropouts, (unsigned long)s->longest_gap_ms);
        if (s->lat_n) {
            printf("      latency (last %u hits): last %.2f, mean %.2f, sd %.2f, min %.2f, max %.2f ms\n",
                   s->lat_n, s->lat_last_us / 1000.0, s->lat_mean_us / 1000.0, s->lat_sd_us / 1000.0,
                   s->lat_min_us / 1000.0, s->lat_max_us / 1000.0);
        }
    }
}

static void handle(char *line)
{
    char *cmd = strtok(line, " \t");
    char *a1 = strtok(NULL, " \t");
    char *a2 = strtok(NULL, " \t");
    if (!cmd) {
        return;
    }
    long v1 = a1 ? strtol(a1, NULL, 10) : -1;
    long v2 = a2 ? strtol(a2, NULL, 10) : -1;

    if (!strcmp(cmd, "help")) {
        printf("commands: stats | link | linkreset | tune [drum note] | drums [2-4] | touchtest on|off |\n"
               "          test on|off | note <0-127> [vel] | off <note> | alloff |\n"
               "          chan <1-16> | prog <0-127> | timeout <ms> | reboot | bootloader\n");
    } else if (!strcmp(cmd, "link")) {
        print_link();
    } else if (!strcmp(cmd, "linkreset")) {
        hub_link_reset_stats();
        printf("link stats reset\n");
    } else if (!strcmp(cmd, "keys")) {
        int st, held;
        hub_power_debug(&st, &held);
        printf("GPIO0 (BOOT/minus) %d | GPIO4 (plus) %d | GPIO5 (PWR) %d | power: %s, held %d ms\n",
               gpio_get_level(GPIO_NUM_0), gpio_get_level(GPIO_NUM_4), gpio_get_level(GPIO_NUM_5),
               st ? "ready" : "waiting for first release", held);
    } else if (!strcmp(cmd, "touchtest")) {
        bool on = a1 && !strcmp(a1, "on");
        hub_display_touch_test(on);
        printf("touch test %s\n", on ? "on: tap the centre of each cross" : "off");
    } else if (!strcmp(cmd, "tune") || !strcmp(cmd, "drums")) {
        if (!strcmp(cmd, "tune") && v1 >= 0 && v1 < TP_MAX_DRUMS && v2 >= TP_NOTE_MIN && v2 <= TP_NOTE_MAX) {
            hub_link_set_drum_note((uint8_t)v1, (uint8_t)v2);
            hub_link_save_drums();
        } else if (!strcmp(cmd, "drums") && v1 >= TP_MIN_DRUMS && v1 <= TP_MAX_DRUMS) {
            hub_link_set_n_drums((uint8_t)v1);
            hub_link_save_drums();
        } else if (a1) {
            printf("tune <0-%d> <%d-%d> | drums <%d-%d>\n", TP_MAX_DRUMS - 1, TP_NOTE_MIN, TP_NOTE_MAX,
                   TP_MIN_DRUMS, TP_MAX_DRUMS);
        }
        char nb[6];
        int n = hub_link_n_drums();
        printf("%d drums, left to right:\n", n);
        for (int d = 0; d < TP_MAX_DRUMS; d++) {
            printf("drum %d: %s%s\n", d, tp_note_name(hub_link_drum_note((uint8_t)d), nb),
                   d < n ? "" : " (not in use)");
        }
    } else if (!strcmp(cmd, "stats")) {
        print_stats();
    } else if (!strcmp(cmd, "test") && a1) {
        hub_test_notes_enable(!strcmp(a1, "on"));
        printf("test notes %s\n", s_test_on ? "on" : "off");
    } else if (!strcmp(cmd, "note") && v1 >= 0 && v1 <= 127) {
        midi_out_note_on((uint8_t)v1, v2 > 0 ? (uint8_t)v2 : 100);
    } else if (!strcmp(cmd, "off") && v1 >= 0 && v1 <= 127) {
        midi_out_note_off((uint8_t)v1);
    } else if (!strcmp(cmd, "alloff")) {
        midi_out_all_off();
    } else if (!strcmp(cmd, "chan") && v1 >= 1 && v1 <= 16) {
        midi_out_set_channel((uint8_t)v1);
        hub_link_save_midi();
        printf("channel %ld (saved)\n", v1);
    } else if (!strcmp(cmd, "prog") && v1 >= 0 && v1 <= 127) {
        midi_out_set_program((uint8_t)v1);
        hub_link_save_midi();
        printf("program %ld (saved)\n", v1);
    } else if (!strcmp(cmd, "timeout") && v1 >= 100) {
        midi_out_set_timeout_ms((uint32_t)v1);
        hub_link_save_midi();
        printf("safety timeout %ld ms (saved)\n", v1);
    } else if (!strcmp(cmd, "reboot")) {
        printf("rebooting\n");
        vTaskDelay(pdMS_TO_TICKS(100));
        esp_restart();
    } else if (!strcmp(cmd, "bootloader")) {
        hub_usb_reboot_to_bootloader();
    } else {
        printf("unknown or bad command '%s' (try help)\n", cmd);
    }
}

static void console_task(void *arg)
{
    line_t l;
    for (;;) {
        if (xQueueReceive(s_lines, &l, portMAX_DELAY) == pdTRUE) {
            handle(l.text);
        }
    }
}

esp_err_t hub_console_start(void)
{
    s_lines = xQueueCreate(8, sizeof(line_t));
    const esp_timer_create_args_t targs = {.callback = test_tick, .name = "test_notes"};
    esp_timer_create(&targs, &s_test_timer);
    xTaskCreatePinnedToCore(console_task, "console", 4096, NULL, 3, NULL, 0);
    return s_lines ? ESP_OK : ESP_ERR_NO_MEM;
}
