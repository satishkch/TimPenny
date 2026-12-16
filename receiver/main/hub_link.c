#include "hub_link.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "esp_check.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_now.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "midi_out.h"
#include "nvs.h"
#include "nvs_flash.h"

static const char *TAG = "link";

#define RX_QUEUE_LEN    32
#define LOG_QUEUE_LEN   16
#define LAT_WINDOW      64
#define LINK_TASK_PRIO  15        // above TinyUSB (5) and the UI; below Wi-Fi (23)
#define BEACON_PRIO     14

static const uint8_t BROADCAST[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

typedef struct {
    tp_pkt_t pkt;
    uint8_t  mac[6];
    int8_t   rssi;
    uint32_t rx_t;               // hub clock when the callback ran
} rx_t;

typedef struct {
    hub_stick_view_t v;          // stats shown to UI/console (lat_* filled on read)
    int64_t  last_rx;            // esp_timer
    tp_sync_t sync;
    int64_t  last_home;          // esp_timer, 0 = never
    int32_t  lat[LAT_WINDOW];
    uint16_t lat_count, lat_next;
} stick_t;

static QueueHandle_t s_rx_q, s_log_q;
static SemaphoreHandle_t s_lock;
static stick_t s_stick[TP_NUM_STICKS];
static hub_hit_t s_recent[HUB_RECENT_HITS];
static uint8_t s_n_recent;
static volatile uint32_t s_beacons_sent, s_rx_full, s_rx_invalid, s_rx_no_slot;
static uint8_t s_drum_notes[TP_MAX_DRUMS] = TP_DEFAULT_DRUM_NOTES;
static uint8_t s_n_drums = TP_DEFAULT_N_DRUMS;

#define NVS_NS        "hub"
#define NVS_KEY_DRUMS "drums"         // blob: n, then TP_MAX_DRUMS notes
#define NVS_KEY_MIDI  "midi"          // blob: midi_cfg_t

typedef struct __attribute__((packed)) {
    uint8_t  channel;                 // 1-16
    uint8_t  program;                 // 0-127
    uint32_t timeout_ms;              // safety Note Off
} midi_cfg_t;

// Log messages for the low-priority log task.
typedef enum { LOG_HIT, LOG_DAMP, LOG_LINK_UP, LOG_RESTART, LOG_BAD_DRUM, LOG_HOME, LOG_SIDE } log_kind_t;
typedef struct {
    log_kind_t kind;
    uint8_t stick;                // slot
    uint8_t side;                 // what the stick said it is
    hub_hit_t hit;
    uint8_t mac[6];
    uint32_t rx_lat_us;           // event -> radio callback
    uint8_t attempt;
    uint32_t gap_ms;              // LINK_UP: silence before it, 0 = first contact
} log_t;

// ------------------------------------------------------------ helpers

const char *hub_side_name(uint8_t side)
{
    return side == TP_STICK_ID_L ? STICK_NAME_L : side == TP_STICK_ID_R ? STICK_NAME_R : "?";
}

// Sticks are told apart by radio address; the side (= name) is whatever the
// stick says it is today. A new address takes a free slot, or the one that has
// been silent longest if that one is LOST. Call with s_lock held.
static int slot_for(const uint8_t mac[6], int64_t now)
{
    int free_slot = -1, stale = -1;
    for (int i = 0; i < TP_NUM_STICKS; i++) {
        stick_t *st = &s_stick[i];
        if (st->v.seen && !memcmp(st->v.mac, mac, 6)) {
            return i;
        }
        if (!st->v.seen) {
            if (free_slot < 0) {
                free_slot = i;
            }
        } else if (now - st->last_rx >= TP_LINK_TIMEOUT_MS * 1000LL &&
                   (stale < 0 || st->last_rx < s_stick[stale].last_rx)) {
            stale = i;
        }
    }
    int i = free_slot >= 0 ? free_slot : stale;
    if (i >= 0) {
        memset(&s_stick[i], 0, sizeof s_stick[i]);
    }
    return i;
}

static void post_log(const log_t *l)
{
    xQueueSend(s_log_q, l, 0);       // drop rather than wait
}

// ------------------------------------------------------------ ESP-NOW callback (Wi-Fi task)

static void on_recv(const esp_now_recv_info_t *info, const uint8_t *data, int len)
{
    rx_t r;
    r.rx_t = (uint32_t)esp_timer_get_time();
    if (len != (int)sizeof r.pkt) {
        s_rx_invalid++;
        return;
    }
    memcpy(&r.pkt, data, sizeof r.pkt);
    memcpy(r.mac, info->src_addr, 6);
    r.rssi = info->rx_ctrl ? (int8_t)info->rx_ctrl->rssi : 0;
    if (xQueueSend(s_rx_q, &r, 0) != pdTRUE) {
        s_rx_full++;
    }
}

// ------------------------------------------------------------ link task

static void handle_hit(int slot, const rx_t *r)
{
    stick_t *st = &s_stick[slot];
    const tp_pkt_t *p = &r->pkt;
    uint8_t note = p->drum < TP_MAX_DRUMS ? s_drum_notes[p->drum] : 0;
    if (!note) {
        log_t l = {.kind = LOG_BAD_DRUM, .stick = slot, .side = p->stick_id, .hit.drum = p->drum};
        post_log(&l);
        return;
    }

    midi_out_note_on(note, p->velocity);                 // first: nothing else waits on it
    uint32_t t_midi = (uint32_t)esp_timer_get_time();

    hub_hit_t h = {
        .t_ms = t_midi / 1000,
        .stick = (uint8_t)slot,
        .side = p->stick_id,
        .drum = p->drum,
        .note = note,
        .velocity = p->velocity,
        .fake = p->flags & TP_FLAG_FAKE_HIT,
    };
    uint32_t offset, rx_lat = 0;
    if (tp_sync_offset(&st->sync, &offset, NULL)) {
        uint32_t t_event = tp_sync_to_hub(p->t_us, offset);
        h.has_latency = true;
        h.latency_us = (int32_t)(t_midi - t_event);
        rx_lat = r->rx_t - t_event;
    }

    xSemaphoreTake(s_lock, portMAX_DELAY);
    st->v.hits++;
    if (h.has_latency) {
        st->lat[st->lat_next] = h.latency_us;
        st->lat_next = (st->lat_next + 1) % LAT_WINDOW;
        if (st->lat_count < LAT_WINDOW) {
            st->lat_count++;
        }
        st->v.lat_last_us = h.latency_us;
    }
    memmove(&s_recent[1], &s_recent[0], sizeof s_recent[0] * (HUB_RECENT_HITS - 1));
    s_recent[0] = h;
    if (s_n_recent < HUB_RECENT_HITS) {
        s_n_recent++;
    }
    xSemaphoreGive(s_lock);

    log_t l = {.kind = LOG_HIT, .stick = slot, .side = p->stick_id, .hit = h, .rx_lat_us = rx_lat,
               .attempt = p->attempt};
    post_log(&l);
}

static void link_task(void *arg)
{
    rx_t r;
    for (;;) {
        if (xQueueReceive(s_rx_q, &r, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        const tp_pkt_t *p = &r.pkt;
        if (!tp_pkt_valid(p, sizeof *p) || p->stick_id >= TP_NUM_STICKS ||
            p->type == TP_EV_HUB_BEACON) {
            s_rx_invalid++;
            continue;
        }
        xSemaphoreTake(s_lock, portMAX_DELAY);
        int64_t now = esp_timer_get_time();
        int slot = slot_for(r.mac, now);
        if (slot < 0) {
            xSemaphoreGive(s_lock);
            s_rx_no_slot++;                            // a third stick while two are linked
            continue;
        }
        stick_t *st = &s_stick[slot];
        bool side_changed = st->v.seen && st->v.side != p->stick_id;
        st->v.side = p->stick_id;
        uint32_t gap_ms = st->v.seen ? (uint32_t)((now - st->last_rx) / 1000) : 0;
        bool was_linked = st->v.seen && gap_ms < TP_LINK_TIMEOUT_MS;
        if (st->v.seen && !was_linked) {
            st->v.dropouts++;
        }
        if (gap_ms > st->v.longest_gap_ms) {
            st->v.longest_gap_ms = gap_ms;
        }
        uint32_t restarts = st->v.seq.restarts;
        tp_seq_result_t res = tp_seq_feed(&st->v.seq, p->seq, p->t_us);
        bool first = !st->v.seen;
        st->v.seen = true;
        st->last_rx = now;
        st->v.rssi = r.rssi;
        if (first || r.rssi < st->v.rssi_min) {
            st->v.rssi_min = r.rssi;
        }
        memcpy(st->v.mac, r.mac, 6);
        bool restarted = st->v.seq.restarts != restarts;
        if (restarted) {
            memset(&st->sync, 0, sizeof st->sync);   // its clock restarted too
        }
        xSemaphoreGive(s_lock);

        if (!was_linked) {
            log_t l = {.kind = LOG_LINK_UP, .stick = slot, .side = p->stick_id, .gap_ms = first ? 0 : gap_ms};
            memcpy(l.mac, r.mac, 6);
            post_log(&l);
        } else if (restarted) {
            log_t l = {.kind = LOG_RESTART, .stick = slot, .side = p->stick_id};
            post_log(&l);
        }
        if (side_changed) {
            log_t l = {.kind = LOG_SIDE, .stick = slot, .side = p->stick_id};
            memcpy(l.mac, r.mac, 6);
            post_log(&l);
        }
        if (res == TP_SEQ_DUP) {
            continue;                                  // a resend we already acted on
        }

        switch (p->type) {
        case TP_EV_HIT:
            handle_hit(slot, &r);
            break;
        case TP_EV_DAMP: {
            uint8_t note = p->drum < TP_MAX_DRUMS ? s_drum_notes[p->drum] : 0;
            if (note) {
                midi_out_note_off(note);
            }
            xSemaphoreTake(s_lock, portMAX_DELAY);
            st->v.damps++;
            xSemaphoreGive(s_lock);
            log_t l = {.kind = LOG_DAMP, .stick = slot, .side = p->stick_id, .hit.drum = p->drum, .hit.note = note};
            post_log(&l);
            break;
        }
        case TP_EV_HEARTBEAT:
            xSemaphoreTake(s_lock, portMAX_DELAY);
            if (p->echo_hub_t_us) {
                tp_sync_add(&st->sync, p->echo_hub_t_us, p->echo_rx_t_us, p->t_us, r.rx_t);
            }
            st->v.stick_tx_fail = p->tx_fail;
            st->v.stick_resends = p->tx_resends;
            st->v.battery_mv = p->battery_mv;
            xSemaphoreGive(s_lock);
            break;
        case TP_EV_HOME: {
            xSemaphoreTake(s_lock, portMAX_DELAY);
            st->last_home = esp_timer_get_time();
            xSemaphoreGive(s_lock);
            log_t l = {.kind = LOG_HOME, .stick = slot, .side = p->stick_id};
            post_log(&l);
            break;
        }
        default:
            break;                                     // DRUM_SELECT, BATTERY: later phases
        }
    }
}

// ------------------------------------------------------------ beacon task

static void beacon_task(void *arg)
{
    tp_pkt_t p = {
        .magic = TP_PROTO_MAGIC,
        .version = TP_PROTO_VERSION,
        .type = TP_EV_HUB_BEACON,
        .stick_id = TP_STICK_ID_HUB,
    };
    TickType_t last = xTaskGetTickCount();
    for (;;) {
        vTaskDelayUntil(&last, pdMS_TO_TICKS(TP_BEACON_MS));
        p.seq++;
        tp_beacon_set_drums(&p, s_n_drums, s_drum_notes);
        p.t_us = (uint32_t)esp_timer_get_time();       // t1, as late as possible
        if (esp_now_send(BROADCAST, (const uint8_t *)&p, sizeof p) == ESP_OK) {
            s_beacons_sent++;
        }
    }
}

// ------------------------------------------------------------ log task

static void log_task(void *arg)
{
    log_t l;
    char nb[6];
    for (;;) {
        if (xQueueReceive(s_log_q, &l, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        const char *name = hub_side_name(l.side);
        switch (l.kind) {
        case LOG_HIT:
            if (l.hit.has_latency) {
                ESP_LOGI(TAG, "%s hit%s drum %u (%s) vel %u | latency %.2f ms (radio %.2f)%s",
                         name, l.hit.fake ? " [fake]" : "", l.hit.drum,
                         tp_note_name(l.hit.note, nb), l.hit.velocity,
                         l.hit.latency_us / 1000.0, l.rx_lat_us / 1000.0,
                         l.attempt ? " [resent]" : "");
            } else {
                ESP_LOGI(TAG, "%s hit%s drum %u (%s) vel %u | latency unknown (no clock sync yet)",
                         name, l.hit.fake ? " [fake]" : "", l.hit.drum,
                         tp_note_name(l.hit.note, nb), l.hit.velocity);
            }
            break;
        case LOG_DAMP:
            ESP_LOGI(TAG, "%s damp drum %u", name, l.hit.drum);
            break;
        case LOG_LINK_UP:
            if (l.gap_ms) {
                ESP_LOGW(TAG, "%s back after %lu ms silent (" MACSTR ")", name,
                         (unsigned long)l.gap_ms, MAC2STR(l.mac));
            } else {
                ESP_LOGI(TAG, "%s linked (" MACSTR ")", name, MAC2STR(l.mac));
            }
            break;
        case LOG_RESTART:
            ESP_LOGW(TAG, "%s restarted (seq went back); clock sync reset", name);
            break;
        case LOG_SIDE:
            ESP_LOGI(TAG, "stick " MACSTR " is now %s", MAC2STR(l.mac), name);
            break;
        case LOG_HOME:
            ESP_LOGI(TAG, "%s: straight ahead set", name);
            break;
        case LOG_BAD_DRUM:
            ESP_LOGW(TAG, "%s hit on drum %u, which has no note set (tune <drum> <note>)",
                     name, l.hit.drum);
            break;
        }
    }
}

// ------------------------------------------------------------ API

void hub_link_get_view(hub_link_view_t *v)
{
    memset(v, 0, sizeof *v);
    int64_t now = esp_timer_get_time();
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int i = 0; i < TP_NUM_STICKS; i++) {
        stick_t *st = &s_stick[i];
        hub_stick_view_t *o = &v->stick[i];
        *o = st->v;
        if (o->seen) {
            o->age_ms = (uint32_t)((now - st->last_rx) / 1000);
            o->linked = o->age_ms < TP_LINK_TIMEOUT_MS;
        }
        o->home_ms_ago = st->last_home ? (uint32_t)((now - st->last_home) / 1000) : UINT32_MAX;
        uint32_t off;
        o->synced = tp_sync_offset(&st->sync, &off, &o->rtt_us);
        o->lat_n = st->lat_count;
        if (st->lat_count) {
            int64_t sum = 0;
            int32_t mn = INT32_MAX, mx = INT32_MIN;
            for (int k = 0; k < st->lat_count; k++) {
                sum += st->lat[k];
                mn = st->lat[k] < mn ? st->lat[k] : mn;
                mx = st->lat[k] > mx ? st->lat[k] : mx;
            }
            double mean = (double)sum / st->lat_count, var = 0;
            for (int k = 0; k < st->lat_count; k++) {
                var += (st->lat[k] - mean) * (st->lat[k] - mean);
            }
            o->lat_mean_us = (int32_t)mean;
            o->lat_sd_us = st->lat_count > 1 ? (int32_t)sqrt(var / (st->lat_count - 1)) : 0;
            o->lat_min_us = mn;
            o->lat_max_us = mx;
        }
    }
    for (int i = 0; i < TP_NUM_STICKS; i++) {
        for (int j = 0; j < TP_NUM_STICKS; j++) {
            if (i != j && v->stick[i].linked && v->stick[j].linked &&
                v->stick[i].side == v->stick[j].side) {
                v->stick[i].side_clash = true;
            }
        }
    }
    memcpy(v->recent, s_recent, sizeof s_recent);
    v->n_recent = s_n_recent;
    xSemaphoreGive(s_lock);
    v->beacons_sent = s_beacons_sent;
    v->rx_queue_full = s_rx_full;
    v->rx_invalid = s_rx_invalid;
    v->rx_no_slot = s_rx_no_slot;
}

void hub_link_reset_stats(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int i = 0; i < TP_NUM_STICKS; i++) {
        stick_t *st = &s_stick[i];
        tp_seq_t keep = st->v.seq;
        memset(&st->v.seq, 0, sizeof st->v.seq);
        st->v.seq.started = keep.started;    // keep tracking from where we are
        st->v.seq.last = keep.last;
        st->v.seq.last_t_us = keep.last_t_us;
        st->v.hits = st->v.damps = 0;
        st->v.dropouts = st->v.longest_gap_ms = 0;
        st->v.rssi_min = st->v.rssi;
        st->lat_count = st->lat_next = 0;
        st->v.lat_last_us = 0;
    }
    s_n_recent = 0;
    xSemaphoreGive(s_lock);
    s_rx_full = s_rx_invalid = s_rx_no_slot = 0;
}

void hub_link_set_drum_note(uint8_t drum, uint8_t note)
{
    if (drum < TP_MAX_DRUMS && note >= TP_NOTE_MIN && note <= TP_NOTE_MAX) {
        s_drum_notes[drum] = note;
    }
}

void hub_link_set_n_drums(uint8_t n)
{
    if (n >= TP_MIN_DRUMS && n <= TP_MAX_DRUMS) {
        s_n_drums = n;
    }
}

uint8_t hub_link_n_drums(void)
{
    return s_n_drums;
}

static void drums_load(void)
{
    nvs_handle_t h;
    uint8_t b[1 + TP_MAX_DRUMS];
    size_t len = sizeof b;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) {
        return;                                 // never saved: defaults
    }
    if (nvs_get_blob(h, NVS_KEY_DRUMS, b, &len) == ESP_OK && len == sizeof b) {
        hub_link_set_n_drums(b[0]);
        for (int i = 0; i < TP_MAX_DRUMS; i++) {
            hub_link_set_drum_note(i, b[1 + i]);
        }
    }
    nvs_close(h);
}

static void midi_load(void)
{
    nvs_handle_t h;
    midi_cfg_t m;
    size_t len = sizeof m;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) {
        return;
    }
    if (nvs_get_blob(h, NVS_KEY_MIDI, &m, &len) == ESP_OK && len == sizeof m) {
        midi_out_set_channel(m.channel);           // ignores out-of-range values
        midi_out_set_program(m.program);
        if (m.timeout_ms >= 100) {
            midi_out_set_timeout_ms(m.timeout_ms);
        }
        ESP_LOGI(TAG, "MIDI settings: channel %u, program %u, safety timeout %lu ms",
                 midi_out_channel(), midi_out_program(), (unsigned long)midi_out_timeout_ms());
    }
    nvs_close(h);
}

esp_err_t hub_link_save_midi(void)
{
    midi_cfg_t m = {midi_out_channel(), midi_out_program(), midi_out_timeout_ms()};
    nvs_handle_t h;
    ESP_RETURN_ON_ERROR(nvs_open(NVS_NS, NVS_READWRITE, &h), TAG, "nvs open");
    esp_err_t err = nvs_set_blob(h, NVS_KEY_MIDI, &m, sizeof m);
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    return err;
}

esp_err_t hub_link_save_drums(void)
{
    uint8_t b[1 + TP_MAX_DRUMS] = {s_n_drums};
    memcpy(b + 1, s_drum_notes, TP_MAX_DRUMS);
    nvs_handle_t h;
    ESP_RETURN_ON_ERROR(nvs_open(NVS_NS, NVS_READWRITE, &h), TAG, "nvs open");
    uint8_t old[sizeof b];
    size_t len = sizeof old;
    esp_err_t err = ESP_OK;
    if (nvs_get_blob(h, NVS_KEY_DRUMS, old, &len) != ESP_OK || len != sizeof b || memcmp(old, b, sizeof b)) {
        err = nvs_set_blob(h, NVS_KEY_DRUMS, b, sizeof b);
        if (err == ESP_OK) {
            err = nvs_commit(h);
        }
    }
    nvs_close(h);
    return err;
}

uint8_t hub_link_drum_note(uint8_t drum)
{
    return drum < TP_MAX_DRUMS ? s_drum_notes[drum] : 0;
}

esp_err_t hub_link_start(void)
{
    s_lock = xSemaphoreCreateMutex();
    s_rx_q = xQueueCreate(RX_QUEUE_LEN, sizeof(rx_t));
    s_log_q = xQueueCreate(LOG_QUEUE_LEN, sizeof(log_t));
    ESP_RETURN_ON_FALSE(s_lock && s_rx_q && s_log_q, ESP_ERR_NO_MEM, TAG, "alloc");

    esp_err_t err = nvs_flash_init();          // Wi-Fi keeps calibration data in NVS
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_RETURN_ON_ERROR(nvs_flash_erase(), TAG, "nvs erase");
        err = nvs_flash_init();
    }
    ESP_RETURN_ON_ERROR(err, TAG, "nvs");
    drums_load();
    midi_load();
    ESP_RETURN_ON_ERROR(esp_netif_init(), TAG, "netif");
    err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        return err;
    }
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_RETURN_ON_ERROR(esp_wifi_init(&cfg), TAG, "wifi init");
    ESP_RETURN_ON_ERROR(esp_wifi_set_storage(WIFI_STORAGE_RAM), TAG, "wifi storage");
    ESP_RETURN_ON_ERROR(esp_wifi_set_mode(WIFI_MODE_STA), TAG, "wifi mode");
    ESP_RETURN_ON_ERROR(esp_wifi_start(), TAG, "wifi start");
    ESP_RETURN_ON_ERROR(esp_wifi_set_ps(WIFI_PS_NONE), TAG, "wifi ps");
    ESP_RETURN_ON_ERROR(esp_wifi_set_channel(TP_WIFI_CHANNEL, WIFI_SECOND_CHAN_NONE), TAG, "channel");

    ESP_RETURN_ON_ERROR(esp_now_init(), TAG, "esp_now");
    ESP_RETURN_ON_ERROR(esp_now_register_recv_cb(on_recv), TAG, "recv cb");
    esp_now_peer_info_t bc = {.channel = TP_WIFI_CHANNEL, .ifidx = WIFI_IF_STA, .encrypt = false};
    memcpy(bc.peer_addr, BROADCAST, 6);
    ESP_RETURN_ON_ERROR(esp_now_add_peer(&bc), TAG, "broadcast peer");

    BaseType_t ok = xTaskCreatePinnedToCore(link_task, "link", 4096, NULL, LINK_TASK_PRIO, NULL, 1);
    ok &= xTaskCreatePinnedToCore(beacon_task, "beacon", 3072, NULL, BEACON_PRIO, NULL, 1);
    ok &= xTaskCreatePinnedToCore(log_task, "linklog", 4096, NULL, 2, NULL, 0);
    ESP_RETURN_ON_FALSE(ok == pdPASS, ESP_ERR_NO_MEM, TAG, "tasks");

    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    ESP_LOGI(TAG, "ESP-NOW on channel %d, hub " MACSTR ", beacon every %d ms",
             TP_WIFI_CHANNEL, MAC2STR(mac), TP_BEACON_MS);
    return ESP_OK;
}
