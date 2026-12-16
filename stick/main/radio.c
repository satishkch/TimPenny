#include "radio.h"

#include <string.h>

#include "battery.h"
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
#include "freertos/task.h"
#include "settings.h"
#include "tp_proto.h"

static const char *TAG = "radio";

#define EVENT_QUEUE_LEN   16
#define SEND_TIMEOUT_MS   50     // the send callback normally comes within ~1-5 ms
#define LOOP_MS           20     // link task wakes at least this often

static QueueHandle_t s_events;
static TaskHandle_t s_task;
static volatile uint32_t s_hb_ms = TP_HEARTBEAT_MS;

// Written by the Wi-Fi task (beacon callback), read by the link task.
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static uint8_t s_beacon_mac[6];
static bool s_beacon_seen;
static uint32_t s_beacon_t1, s_beacon_t2;    // hub send time, our receive time
static int64_t s_beacon_at;
static int8_t s_beacon_rssi;
static uint32_t s_beacons;
static uint8_t s_hub_n_drums, s_hub_notes[4];  // the Hub's drum set (0 = not sent)

// Link task only.
static uint8_t s_hub_mac[6];
static bool s_hub_known;
static uint16_t s_seq;
static radio_stats_t s_stats;
static volatile int64_t s_cb_at;     // when the last send callback ran

typedef struct {
    tp_pkt_t pkt;
    int64_t queued_at;
} event_t;

// ------------------------------------------------------------ callbacks (Wi-Fi task)

static void on_recv(const esp_now_recv_info_t *info, const uint8_t *data, int len)
{
    uint32_t now = (uint32_t)esp_timer_get_time();
    const tp_pkt_t *p = (const tp_pkt_t *)data;
    if (!tp_pkt_valid(p, len) || p->type != TP_EV_HUB_BEACON) {
        return;
    }
    portENTER_CRITICAL(&s_mux);
    memcpy(s_beacon_mac, info->src_addr, 6);
    s_beacon_t1 = p->t_us;
    s_beacon_t2 = now;
    s_beacon_at = esp_timer_get_time();
    s_beacon_rssi = info->rx_ctrl ? (int8_t)info->rx_ctrl->rssi : 0;
    s_beacons++;
    s_beacon_seen = true;
    s_hub_n_drums = tp_beacon_drums(p, s_hub_notes);
    portEXIT_CRITICAL(&s_mux);
}

static void on_sent(const esp_now_send_info_t *tx_info, esp_now_send_status_t status)
{
    s_cb_at = esp_timer_get_time();
    if (s_task) {
        xTaskNotify(s_task, status == ESP_NOW_SEND_SUCCESS ? 1 : 2, eSetValueWithOverwrite);
    }
}

// ------------------------------------------------------------ link task

static void update_hub_peer(void)
{
    uint8_t mac[6];
    bool seen;
    portENTER_CRITICAL(&s_mux);
    seen = s_beacon_seen;
    memcpy(mac, s_beacon_mac, 6);
    portEXIT_CRITICAL(&s_mux);
    if (!seen || (s_hub_known && !memcmp(mac, s_hub_mac, 6))) {
        return;
    }
    if (s_hub_known) {
        esp_now_del_peer(s_hub_mac);
    }
    esp_now_peer_info_t peer = {
        .channel = TP_WIFI_CHANNEL,
        .ifidx = WIFI_IF_STA,
        .encrypt = false,
    };
    memcpy(peer.peer_addr, mac, 6);
    esp_err_t err = esp_now_add_peer(&peer);
    if (err != ESP_OK && err != ESP_ERR_ESPNOW_EXIST) {
        ESP_LOGE(TAG, "add hub peer: %s", esp_err_to_name(err));
        return;
    }
    memcpy(s_hub_mac, mac, 6);
    s_hub_known = true;
    ESP_LOGI(TAG, "hub found: " MACSTR ", sending unicast", MAC2STR(mac));
}

// Send one packet, resending on failure. Returns true once the Hub's radio ACKed it.
static bool send_reliable(tp_pkt_t *p, int max_attempts)
{
    for (int a = 0; a < max_attempts; a++) {
        p->attempt = (uint8_t)a;
        if (a) {
            s_stats.resends++;
        }
        xTaskNotifyStateClear(NULL);
        ulTaskNotifyValueClear(NULL, UINT32_MAX);
        if (esp_now_send(s_hub_mac, (const uint8_t *)p, sizeof *p) != ESP_OK) {
            continue;
        }
        uint32_t v = 0;
        if (xTaskNotifyWait(0, UINT32_MAX, &v, pdMS_TO_TICKS(SEND_TIMEOUT_MS)) && v == 1) {
            s_stats.tx_ok++;
            return true;
        }
    }
    s_stats.tx_fail++;
    return false;
}

static void fill_header(tp_pkt_t *p, uint8_t type)
{
    p->magic = TP_PROTO_MAGIC;
    p->version = TP_PROTO_VERSION;
    p->type = type;
    p->stick_id = settings_side();      // can change at run time (`side`)
    p->seq = s_seq++;
}

static void send_heartbeat(void)
{
    tp_pkt_t p = {0};
    fill_header(&p, TP_EV_HEARTBEAT);
    portENTER_CRITICAL(&s_mux);
    p.echo_hub_t_us = s_beacon_t1;
    p.echo_rx_t_us = s_beacon_t2;
    portEXIT_CRITICAL(&s_mux);
    p.tx_fail = (uint16_t)s_stats.tx_fail;
    p.tx_resends = (uint16_t)s_stats.resends;
    p.battery_mv = battery_last_mv();            // 0 until the screen's first read
    p.t_us = (uint32_t)esp_timer_get_time();     // t3, as late as possible
    s_stats.sent++;
    send_reliable(&p, 1);                        // the next one replaces it anyway
}

static void link_task(void *arg)
{
    int64_t next_hb = esp_timer_get_time();
    for (;;) {
        int64_t now = esp_timer_get_time();
        int64_t wait_us = next_hb - now;
        TickType_t wait = wait_us <= 0 ? 0 : pdMS_TO_TICKS(wait_us / 1000 + 1);
        if (wait > pdMS_TO_TICKS(LOOP_MS)) {
            wait = pdMS_TO_TICKS(LOOP_MS);
        }

        event_t ev;
        if (xQueueReceive(s_events, &ev, wait) == pdTRUE) {
            update_hub_peer();
            if (!s_hub_known) {
                s_stats.no_hub++;
                continue;
            }
            fill_header(&ev.pkt, ev.pkt.type);
            s_stats.sent++;
            int64_t t_deq = esp_timer_get_time();
            send_reliable(&ev.pkt, TP_MAX_ATTEMPTS);
            int64_t t_done = esp_timer_get_time();
            uint32_t took = (uint32_t)(t_done - ev.queued_at);
            if (took > s_stats.max_send_us) {
                s_stats.max_send_us = took;
            }
            if (took > 4000) {
                ESP_LOGW(TAG, "slow event %lu us: queue %lu, send->cb %lu, cb->task %lu",
                         (unsigned long)took, (unsigned long)(t_deq - ev.queued_at),
                         (unsigned long)(s_cb_at - t_deq), (unsigned long)(t_done - s_cb_at));
            }
            continue;                            // events before heartbeats
        }

        update_hub_peer();
        if (esp_timer_get_time() >= next_hb) {
            next_hb += (int64_t)s_hb_ms * 1000;
            if (next_hb < esp_timer_get_time()) {
                next_hb = esp_timer_get_time() + (int64_t)s_hb_ms * 1000;
            }
            if (s_hub_known) {
                send_heartbeat();
            }
        }
    }
}

// ------------------------------------------------------------ API

static void queue_event(const tp_pkt_t *p)
{
    event_t ev = {.pkt = *p, .queued_at = esp_timer_get_time()};
    if (!s_events || xQueueSend(s_events, &ev, 0) != pdTRUE) {
        s_stats.queue_full++;
    }
}

void radio_send_hit(uint32_t t_us, uint8_t drum, uint8_t velocity,
                    int16_t peak_gyro_dps, uint16_t peak_acc_mg, uint8_t flags)
{
    tp_pkt_t p = {
        .type = TP_EV_HIT,
        .t_us = t_us,
        .drum = drum,
        .velocity = velocity < 1 ? 1 : velocity > 127 ? 127 : velocity,
        .flags = flags,
        .peak_gyro_dps = peak_gyro_dps,
        .peak_acc_mg = peak_acc_mg,
    };
    queue_event(&p);
}

void radio_send_damp(uint32_t t_us, uint8_t drum)
{
    tp_pkt_t p = {.type = TP_EV_DAMP, .t_us = t_us, .drum = drum};
    queue_event(&p);
}

void radio_send_home(uint32_t t_us)
{
    tp_pkt_t p = {.type = TP_EV_HOME, .t_us = t_us};
    queue_event(&p);
}

void radio_set_heartbeat_ms(uint32_t ms)
{
    if (ms >= 10 && ms <= 5000) {
        s_hb_ms = ms;
    }
}

uint32_t radio_heartbeat_ms(void)
{
    return s_hb_ms;
}

void radio_get_stats(radio_stats_t *out)
{
    *out = s_stats;
    s_stats.max_send_us = 0;
    out->hub_known = s_hub_known;
    memcpy(out->hub_mac, s_hub_mac, 6);
    portENTER_CRITICAL(&s_mux);
    out->beacons = s_beacons;
    out->beacon_rssi = s_beacon_rssi;
    int64_t at = s_beacon_at;
    portEXIT_CRITICAL(&s_mux);
    out->beacon_age_ms = at ? (uint32_t)((esp_timer_get_time() - at) / 1000) : UINT32_MAX;
}

uint8_t radio_drum_set(uint8_t notes[4])
{
    portENTER_CRITICAL(&s_mux);
    uint8_t n = s_hub_n_drums;
    memcpy(notes, s_hub_notes, 4);
    portEXIT_CRITICAL(&s_mux);
    return n;
}

radio_link_t radio_link(void)
{
    portENTER_CRITICAL(&s_mux);
    int64_t at = s_beacon_at;
    portEXIT_CRITICAL(&s_mux);
    if (!at) {
        return RADIO_SEARCHING;
    }
    // Beacons come every TP_BEACON_MS; allow a few to go missing.
    return esp_timer_get_time() - at < 5 * TP_BEACON_MS * 1000LL ? RADIO_LINKED : RADIO_LOST;
}

esp_err_t radio_start(void)
{
    // NVS (which Wi-Fi needs) is already up: settings_init().
    ESP_RETURN_ON_ERROR(esp_netif_init(), TAG, "netif");
    esp_err_t err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        return err;
    }

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_RETURN_ON_ERROR(esp_wifi_init(&cfg), TAG, "wifi init");
    ESP_RETURN_ON_ERROR(esp_wifi_set_storage(WIFI_STORAGE_RAM), TAG, "wifi storage");
    ESP_RETURN_ON_ERROR(esp_wifi_set_mode(WIFI_MODE_STA), TAG, "wifi mode");
    ESP_RETURN_ON_ERROR(esp_wifi_start(), TAG, "wifi start");
    ESP_RETURN_ON_ERROR(esp_wifi_set_ps(WIFI_PS_NONE), TAG, "wifi ps");   // lowest latency
    ESP_RETURN_ON_ERROR(esp_wifi_set_channel(TP_WIFI_CHANNEL, WIFI_SECOND_CHAN_NONE), TAG, "channel");

    ESP_RETURN_ON_ERROR(esp_now_init(), TAG, "esp_now");
    ESP_RETURN_ON_ERROR(esp_now_register_recv_cb(on_recv), TAG, "recv cb");
    ESP_RETURN_ON_ERROR(esp_now_register_send_cb(on_sent), TAG, "send cb");

    s_events = xQueueCreate(EVENT_QUEUE_LEN, sizeof(event_t));
    ESP_RETURN_ON_FALSE(s_events, ESP_ERR_NO_MEM, TAG, "queue");
    BaseType_t ok = xTaskCreatePinnedToCore(link_task, "link", 4096, NULL, 12, &s_task, 0);
    ESP_RETURN_ON_FALSE(ok == pdPASS, ESP_ERR_NO_MEM, TAG, "task");

    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    ESP_LOGI(TAG, "ESP-NOW on channel %d, me " MACSTR "; waiting for the Hub's beacon",
             TP_WIFI_CHANNEL, MAC2STR(mac));
    return ESP_OK;
}
