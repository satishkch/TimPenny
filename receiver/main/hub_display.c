#include "hub_display.h"

#include <stdio.h>
#include <string.h>

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/spi_master.h"
#include "esp_check.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_lcd_touch_cst816s.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_lvgl_port.h"
#include "hub_link.h"
#include "hub_usb.h"
#include "midi_out.h"
#include "timpenny.h"

static const char *TAG = "display";

// Waveshare ESP32-S3-Touch-LCD-1.54 (docs/pinmap-154.md; panel settings match
// a known-working firmware for this board).
#define LCD_HOST      SPI3_HOST
#define PIN_LCD_CLK   GPIO_NUM_38
#define PIN_LCD_MOSI  GPIO_NUM_39
#define PIN_LCD_CS    GPIO_NUM_21
#define PIN_LCD_DC    GPIO_NUM_45
#define PIN_LCD_RST   GPIO_NUM_40
#define PIN_LCD_BL    GPIO_NUM_46     // not inverted: 1 = on
#define LCD_SPI_MODE  3
#define LCD_PCLK_HZ   (40 * 1000 * 1000)
#define LCD_W         240
#define LCD_H         240
// Touch: CST816S at 0x15 on the shared I2C bus, 100 kHz (pinmap).
#define TP_I2C_PORT   I2C_NUM_0
#define PIN_I2C_SCL   GPIO_NUM_41
#define PIN_I2C_SDA   GPIO_NUM_42
#define PIN_TP_RST    GPIO_NUM_47
#define PIN_TP_INT    GPIO_NUM_48
#define TP_I2C_HZ     (100 * 1000)

#define DRUMS_IDLE_MS 30000           // the Drums screen closes by itself

#define COL_BG     0x101418
#define COL_TEXT   0xE8E8E8
#define COL_DIM    0x8A949E
#define COL_OK     0x3DDC84
#define COL_BAD    0xFF5A5A
#define COL_ACCENT 0xFFB347

static lv_obj_t *s_midi, *s_stick_lbl[TP_NUM_STICKS], *s_lat, *s_drums_lbl, *s_hits;
static lv_obj_t *s_home_scr, *s_debug_scr, *s_drums_scr;
static const uint32_t k_drum_colors[TP_MAX_DRUMS] = TP_DRUM_COLORS;

static lv_obj_t *label(lv_obj_t *parent, const lv_font_t *font, uint32_t color, int y)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_obj_set_width(l, LCD_W - 12);
    lv_obj_set_pos(l, 6, y);
    lv_label_set_long_mode(l, LV_LABEL_LONG_CLIP);   // never wrap into the next row
    lv_label_set_text(l, "");
    return l;
}

static void fmt_ms(char *buf, size_t n, int32_t us)
{
    snprintf(buf, n, "%ld.%ld", (long)(us / 1000), (long)((us < 0 ? -us : us) % 1000 / 100));
}

static void refresh(lv_timer_t *t)
{
    hub_link_view_t v;
    hub_link_get_view(&v);
    midi_out_stats_t m;
    midi_out_get_stats(&m);

    lv_label_set_text_fmt(s_midi, "USB MIDI %s | ch %u",
                          hub_usb_mounted() ? "connected" : "not connected", midi_out_channel());
    lv_obj_set_style_text_color(s_midi, lv_color_hex(hub_usb_mounted() ? COL_OK : COL_BAD), 0);

    for (int i = 0; i < TP_NUM_STICKS; i++) {
        const hub_stick_view_t *s = &v.stick[i];
        const char *name = hub_side_name(s->side);
        if (!s->seen) {
            lv_label_set_text(s_stick_lbl[i], "stick  waiting...");
            lv_obj_set_style_text_color(s_stick_lbl[i], lv_color_hex(COL_DIM), 0);
            continue;
        }
        uint32_t total = s->seq.received + s->seq.missing;
        uint32_t loss_x10 = total ? (uint32_t)((uint64_t)s->seq.missing * 1000u / total) : 0;
        if (s->side_clash) {                              // both say the same hand
            lv_label_set_text_fmt(s_stick_lbl[i], "%s  same side as the other!", name);
            lv_obj_set_style_text_color(s_stick_lbl[i], lv_color_hex(COL_BAD), 0);
            continue;
        }
        if (s->linked && s->home_ms_ago < 3000) {        // confirm a BOOT hold for 3 s
            lv_label_set_text_fmt(s_stick_lbl[i], "%s  straight ahead set", name);
            lv_obj_set_style_text_color(s_stick_lbl[i], lv_color_hex(COL_ACCENT), 0);
            continue;
        }
        if (s->linked) {
            char drops[24] = "";
            if (s->dropouts) {      // stays visible after a walk-away test
                snprintf(drops, sizeof drops, "  drop %lu", (unsigned long)s->dropouts);
            }
            lv_label_set_text_fmt(s_stick_lbl[i], "%s  %d dBm  lost %lu.%lu%%%s", name, s->rssi,
                                  (unsigned long)(loss_x10 / 10), (unsigned long)(loss_x10 % 10), drops);
        } else {
            lv_label_set_text_fmt(s_stick_lbl[i], "%s  LOST (%lu s)", name,
                                  (unsigned long)(s->age_ms / 1000));
        }
        lv_obj_set_style_text_color(s_stick_lbl[i],
                                    lv_color_hex(!s->linked ? COL_BAD : s->dropouts ? COL_ACCENT : COL_OK), 0);
    }

    // Latency: the stick with the most recent hit.
    int src = -1;
    if (v.n_recent && v.recent[0].stick < TP_NUM_STICKS) {
        src = v.recent[0].stick;
    }
    if (src >= 0 && v.stick[src].lat_n) {
        const hub_stick_view_t *s = &v.stick[src];
        char last[12], mean[12], sd[12], mx[12];
        fmt_ms(last, sizeof last, s->lat_last_us);
        fmt_ms(mean, sizeof mean, s->lat_mean_us);
        fmt_ms(sd, sizeof sd, s->lat_sd_us);
        fmt_ms(mx, sizeof mx, s->lat_max_us);
        lv_label_set_text_fmt(s_lat, "%s ms  %s, last %u hits\navg %s  jitter %s  max %s",
                              last, hub_side_name(s->side), s->lat_n, mean, sd, mx);
    } else {
        lv_label_set_text(s_lat, "-- ms  motion to MIDI latency\npress BOOT on a stick");
    }

    char dl[48] = "drums", nb2[6];
    size_t dn = 5;
    for (int i = 0; i < hub_link_n_drums(); i++) {
        dn += snprintf(dl + dn, sizeof dl - dn, " %s", tp_note_name(hub_link_drum_note(i), nb2));
    }
    snprintf(dl + dn, sizeof dl - dn, "  (tap: home)");
    lv_label_set_text(s_drums_lbl, dl);

    char buf[160] = "", nb[6], ms[12];
    size_t n = 0;
    for (int i = 0; i < v.n_recent && i < 4; i++) {
        const hub_hit_t *h = &v.recent[i];
        if (h->has_latency) {
            fmt_ms(ms, sizeof ms, h->latency_us);
        } else {
            snprintf(ms, sizeof ms, "?");
        }
        n += snprintf(buf + n, sizeof buf - n, "%s%-5s %-3s v%u  %s ms%s", i ? "\n" : "",
                      hub_side_name(h->side),
                      tp_note_name(h->note, nb), h->velocity, ms, h->fake ? " btn" : "");
    }
    lv_label_set_text(s_hits, buf);
}


// ------------------------------------------------------------ Drums screen
// Tap the status screen to open. Top: 2 | 3 | 4 drums. Middle: the drums as
// circles in an arc, left to right as they stand in front of the player, each
// showing its note; the whole column above and below a circle is its tap
// target. Tapping a drum opens the note editor over the whole screen.
// Changes go to the sticks at once (next beacon); they are saved on Done, or
// when the screen closes itself after DRUMS_IDLE_MS untouched.

#define SEG_Y      8
#define SEG_H      38
#define DRUMS_Y    50
#define DRUMS_H    150
#define DONE_Y     204
#define DONE_H     32

static lv_timer_t *s_drums_idle;
static lv_obj_t *s_seg[3];
static lv_obj_t *s_col[TP_MAX_DRUMS], *s_circle[TP_MAX_DRUMS], *s_circle_lbl[TP_MAX_DRUMS];
static lv_obj_t *s_edit, *s_edit_title, *s_edit_note;
static int s_edit_drum = -1;

static const char *drum_position(int i, int n)
{
    if (i == 0) {
        return "left";
    }
    if (i == n - 1) {
        return "right";
    }
    if (n == 3) {
        return "middle";
    }
    return i == 1 ? "left middle" : "right middle";
}

static void style_button(lv_obj_t *b, bool selected)
{
    lv_obj_set_style_bg_color(b, lv_color_hex(selected ? COL_ACCENT : 0x2A3440), 0);
    lv_obj_t *l = lv_obj_get_child(b, 0);
    if (l) {
        lv_obj_set_style_text_color(l, lv_color_hex(selected ? 0x2A1A00 : COL_TEXT), 0);
    }
}

// Circle size, font and the arc (centre heights in the drum area) per count.
static void drums_layout(void)
{
    char nb[6];
    int n = hub_link_n_drums();
    int d = n == 2 ? 88 : n == 3 ? 68 : 52;
    const lv_font_t *font = n == 4 ? &lv_font_montserrat_20 : &lv_font_montserrat_28;
    static const int16_t cy3[3] = {88, 58, 88}, cy4[4] = {90, 64, 64, 90};
    int w = LCD_W / n;
    for (int i = 0; i < 3; i++) {
        style_button(s_seg[i], i + TP_MIN_DRUMS == n);
    }
    for (int i = 0; i < TP_MAX_DRUMS; i++) {
        lv_obj_set_hidden(s_col[i], i >= n);
        if (i >= n) {
            continue;
        }
        int cy = n == 2 ? 75 : n == 3 ? cy3[i] : cy4[i];
        lv_obj_set_pos(s_col[i], i * w, DRUMS_Y);
        lv_obj_set_size(s_col[i], w, DRUMS_H);
        lv_obj_set_size(s_circle[i], d, d);
        lv_obj_set_pos(s_circle[i], (w - d) / 2, cy - d / 2);
        lv_obj_set_style_text_font(s_circle_lbl[i], font, 0);
        lv_label_set_text(s_circle_lbl[i], tp_note_name(hub_link_drum_note(i), nb));
    }
}

static void edit_show(void)
{
    char nb[6];
    int n = hub_link_n_drums();
    lv_label_set_text_fmt(s_edit_title, "drum %d of %d - %s", s_edit_drum + 1, n, drum_position(s_edit_drum, n));
    lv_label_set_text(s_edit_note, tp_note_name(hub_link_drum_note(s_edit_drum), nb));
    lv_obj_set_style_text_color(s_edit_note, lv_color_hex(k_drum_colors[s_edit_drum]), 0);
}

static void edit_close(void)
{
    s_edit_drum = -1;
    lv_obj_set_hidden(s_edit, true);
    drums_layout();
}

static void drums_close(void)
{
    lv_timer_pause(s_drums_idle);
    edit_close();
    esp_err_t err = hub_link_save_drums();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "drum set not saved: %s", esp_err_to_name(err));
    }
    lv_screen_load(s_home_scr);
}

static void drums_idle_cb(lv_timer_t *t)
{
    drums_close();
}

static void open_drums_cb(lv_event_t *e)
{
    edit_close();
    lv_screen_load(s_drums_scr);
    lv_timer_reset(s_drums_idle);
    lv_timer_resume(s_drums_idle);
}

static void done_cb(lv_event_t *e)
{
    drums_close();
}

static void count_cb(lv_event_t *e)
{
    lv_timer_reset(s_drums_idle);
    hub_link_set_n_drums((uint8_t)(intptr_t)lv_event_get_user_data(e));
    drums_layout();
}

static void drum_tap_cb(lv_event_t *e)
{
    lv_timer_reset(s_drums_idle);
    s_edit_drum = (int)(intptr_t)lv_event_get_user_data(e);
    edit_show();
    lv_obj_set_hidden(s_edit, false);
}

// user data: semitones to move (-12, -1, +1, +12)
static void note_step_cb(lv_event_t *e)
{
    lv_timer_reset(s_drums_idle);
    if (s_edit_drum < 0) {
        return;
    }
    int note = hub_link_drum_note(s_edit_drum) + (int)(intptr_t)lv_event_get_user_data(e);
    if (note < TP_NOTE_MIN || note > TP_NOTE_MAX) {
        return;
    }
    hub_link_set_drum_note(s_edit_drum, (uint8_t)note);
    if (lv_event_get_code(e) == LV_EVENT_CLICKED && hub_usb_mounted()) {
        midi_out_note_on((uint8_t)note, 90);           // hear the new note
    }
    edit_show();
}

static void edit_done_cb(lv_event_t *e)
{
    lv_timer_reset(s_drums_idle);
    edit_close();
}

static lv_obj_t *button(lv_obj_t *parent, const char *text, const lv_font_t *font,
                        int x, int y, int w, int h, lv_event_cb_t cb, intptr_t code, bool repeat)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_set_pos(b, x, y);
    lv_obj_set_size(b, w, h);
    lv_obj_set_style_radius(b, 8, 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, (void *)code);
    if (repeat) {
        lv_obj_add_event_cb(b, cb, LV_EVENT_LONG_PRESSED_REPEAT, (void *)code);
    }
    lv_obj_t *l = lv_label_create(b);
    lv_obj_set_style_text_font(l, font, 0);
    lv_label_set_text(l, text);
    lv_obj_center(l);
    style_button(b, false);
    return b;
}

static lv_obj_t *centered_label(lv_obj_t *parent, const lv_font_t *font, uint32_t color, int y)
{
    lv_obj_t *l = label(parent, font, color, y);
    lv_obj_set_pos(l, 0, y);
    lv_obj_set_width(l, LCD_W);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    return l;
}

static void build_note_editor(lv_obj_t *scr)
{
    lv_obj_t *ed = s_edit = lv_obj_create(scr);
    lv_obj_remove_style_all(ed);
    lv_obj_set_size(ed, LCD_W, LCD_H);
    lv_obj_set_style_bg_opa(ed, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(ed, lv_color_hex(COL_BG), 0);
    lv_obj_set_clickable(ed, true);         // taps don't fall through
    lv_obj_set_scrollable(ed, false);

    s_edit_title = centered_label(ed, &lv_font_montserrat_14, COL_DIM, 8);
    s_edit_note = centered_label(ed, &lv_font_montserrat_48, COL_TEXT, 30);
    // Semitone -/+ (56 high) above octave -/+ (48 high): both easy to hit.
    button(ed, "-", &lv_font_montserrat_48, 8, 88, 108, 56, note_step_cb, -1, true);
    button(ed, "+", &lv_font_montserrat_48, 124, 88, 108, 56, note_step_cb, 1, true);
    button(ed, "octave -", &lv_font_montserrat_20, 8, 150, 108, 48, note_step_cb, -12, false);
    button(ed, "octave +", &lv_font_montserrat_20, 124, 150, 108, 48, note_step_cb, 12, false);
    style_button(button(ed, "Done", &lv_font_montserrat_20, 8, DONE_Y, 224, DONE_H, edit_done_cb, 0, false), true);
    lv_obj_set_hidden(ed, true);
}

static void build_drums_screen(void)
{
    lv_obj_t *scr = s_drums_scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(scr, lv_color_hex(COL_BG), 0);
    lv_obj_set_scrollable(scr, false);

    for (int i = 0; i < 3; i++) {
        char t[2] = {(char)('0' + TP_MIN_DRUMS + i), 0};
        s_seg[i] = button(scr, t, &lv_font_montserrat_20, 8 + i * 76, SEG_Y, 72, SEG_H,
                          count_cb, TP_MIN_DRUMS + i, false);
    }

    for (int i = 0; i < TP_MAX_DRUMS; i++) {
        lv_obj_t *col = s_col[i] = lv_obj_create(scr);
        lv_obj_remove_style_all(col);
        lv_obj_set_clickable(col, true);
        lv_obj_set_scrollable(col, false);
        lv_obj_add_event_cb(col, drum_tap_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);

        lv_obj_t *c = s_circle[i] = lv_obj_create(col);
        lv_obj_remove_style_all(c);
        lv_obj_set_clickable(c, false);    // taps go to the column
        lv_obj_set_style_radius(c, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_opa(c, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(c, lv_color_hex(k_drum_colors[i]), 0);
        s_circle_lbl[i] = lv_label_create(c);
        lv_obj_set_style_text_color(s_circle_lbl[i], lv_color_hex(0xFFFFFF), 0);
        lv_obj_center(s_circle_lbl[i]);
    }
    button(scr, "Done", &lv_font_montserrat_20, 8, DONE_Y, 224, DONE_H, done_cb, 0, false);

    build_note_editor(scr);
    drums_layout();

    s_drums_idle = lv_timer_create(drums_idle_cb, DRUMS_IDLE_MS, NULL);
    lv_timer_pause(s_drums_idle);
}

// ------------------------------------------------------------ touch test
// `touchtest on` (Hub console): crosshairs at the corners and centre, a dot
// where the finger is, and each touch logged ("touch down/up x,y"), to see
// whether touches land where the finger is. Blocks the UI while on.

static lv_indev_t *s_touch;
static volatile bool s_touch_test;
static lv_obj_t *s_tt, *s_tt_dot, *s_tt_xy;

static void cross(lv_obj_t *parent, int x, int y)
{
    for (int k = 0; k < 2; k++) {
        lv_obj_t *l = lv_obj_create(parent);
        lv_obj_remove_style_all(l);
        lv_obj_set_style_bg_opa(l, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(l, lv_color_hex(COL_TEXT), 0);
        lv_obj_set_size(l, k ? 2 : 24, k ? 24 : 2);
        lv_obj_set_pos(l, k ? x - 1 : x - 12, k ? y - 12 : y - 1);
    }
}

static void touch_test_tick(lv_timer_t *t)
{
    static bool was_down;
    static lv_point_t last;
    bool on = s_touch_test && s_touch;
    if (on != !lv_obj_is_hidden(s_tt)) {
        lv_obj_set_hidden(s_tt, !on);
        lv_obj_set_hidden(s_tt_dot, true);
        lv_label_set_text(s_tt_xy, "tap the centre of each cross");
        was_down = false;
    }
    if (!on) {
        return;
    }
    bool down = lv_indev_get_state(s_touch) == LV_INDEV_STATE_PRESSED;
    if (down) {
        lv_indev_get_point(s_touch, &last);
        lv_obj_set_pos(s_tt_dot, last.x - 5, last.y - 5);
        lv_obj_set_hidden(s_tt_dot, false);
        lv_label_set_text_fmt(s_tt_xy, "%d, %d", (int)last.x, (int)last.y);
        if (!was_down) {
            ESP_LOGI(TAG, "touch down %d,%d", (int)last.x, (int)last.y);
        }
    } else if (was_down) {
        ESP_LOGI(TAG, "touch up %d,%d", (int)last.x, (int)last.y);
    }
    was_down = down;
}

static void build_touch_test(void)
{
    lv_obj_t *tt = s_tt = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(tt);
    lv_obj_set_size(tt, LCD_W, LCD_H);
    lv_obj_set_style_bg_opa(tt, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(tt, lv_color_hex(0x000000), 0);
    lv_obj_set_clickable(tt, true);         // swallow taps
    lv_obj_set_scrollable(tt, false);
    static const int16_t pts[5][2] = {{20, 20}, {220, 20}, {120, 120}, {20, 220}, {220, 220}};
    for (int i = 0; i < 5; i++) {
        cross(tt, pts[i][0], pts[i][1]);
    }
    s_tt_xy = centered_label(tt, &lv_font_montserrat_14, COL_ACCENT, 150);
    s_tt_dot = lv_obj_create(tt);
    lv_obj_remove_style_all(s_tt_dot);
    lv_obj_set_size(s_tt_dot, 10, 10);
    lv_obj_set_style_radius(s_tt_dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(s_tt_dot, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(s_tt_dot, lv_color_hex(COL_BAD), 0);
    lv_obj_set_clickable(s_tt_dot, false);
    lv_obj_set_hidden(tt, true);
    lv_timer_create(touch_test_tick, 30, NULL);
}

// ------------------------------------------------------------ notice

static lv_obj_t *s_notice, *s_notice_lbl;
static lv_timer_t *s_notice_timer;

static void notice_hide_cb(lv_timer_t *t)
{
    lv_timer_pause(s_notice_timer);
    lv_obj_set_hidden(s_notice, true);
}

void hub_display_notice(const char *text, uint32_t ms)
{
    if (!s_notice || !lvgl_port_lock(1000)) {
        return;
    }
    if (!text) {
        notice_hide_cb(NULL);
    } else {
        lv_label_set_text(s_notice_lbl, text);
        lv_obj_set_hidden(s_notice, false);
        if (ms) {
            lv_timer_set_period(s_notice_timer, ms);
            lv_timer_reset(s_notice_timer);
            lv_timer_resume(s_notice_timer);
        } else {
            lv_timer_pause(s_notice_timer);
        }
    }
    lvgl_port_unlock();
}

static void build_notice(void)
{
    lv_obj_t *n = s_notice = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(n);
    lv_obj_set_size(n, 216, 120);
    lv_obj_center(n);
    lv_obj_set_style_radius(n, 12, 0);
    lv_obj_set_style_bg_opa(n, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(n, lv_color_hex(0x2A3440), 0);
    lv_obj_set_style_border_width(n, 2, 0);
    lv_obj_set_style_border_color(n, lv_color_hex(COL_ACCENT), 0);
    lv_obj_set_scrollable(n, false);
    s_notice_lbl = lv_label_create(n);
    lv_obj_set_style_text_font(s_notice_lbl, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(s_notice_lbl, lv_color_hex(COL_TEXT), 0);
    lv_obj_set_style_text_align(s_notice_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_center(s_notice_lbl);
    lv_obj_set_hidden(n, true);
    s_notice_timer = lv_timer_create(notice_hide_cb, 1000, NULL);
    lv_timer_pause(s_notice_timer);
}

void hub_display_touch_test(bool on)
{
    s_touch_test = on;
}

// ------------------------------------------------------------ home screen
// What the player looks at: "TimPenny Hub", USB MIDI state, a card per stick
// (Tim left, Penny right) coloured by link state that flashes in the drum's
// colour on each hit, and the drum set at the bottom (tap: Drums screen).
// Long press the header: the debug screen (the text status); tap it to come
// back. Labels and colours are only set when they change.

#define HOME_TICK_MS  40
#define HIT_FLASH_MS  200
#define CARD_Y        62
#define CARD_H        112
#define BAR_Y         184
#define BAR_H         50

typedef enum { CARD_WAIT, CARD_LINKED, CARD_LOST, CARD_CLASH, CARD_FLASH } card_kind_t;

typedef struct {
    lv_obj_t *box, *name, *side, *batt, *state;
    int kind, drum;            // as shown
    int batt_pct;              // as shown, -1 = hidden
    char text[24];
    int64_t flash_until;
} card_t;

static card_t s_card[TP_NUM_STICKS];       // index = side (TP_STICK_ID_L / _R)
static lv_obj_t *s_home_midi, *s_bar, *s_bar_dot[TP_MAX_DRUMS], *s_bar_lbl[TP_MAX_DRUMS];
static int s_home_mounted = -1;
static uint32_t s_bar_key = UINT32_MAX;
static uint32_t s_last_hit_t = UINT32_MAX;
static uint8_t s_last_hit_stick = 0xFF;

static void card_show(card_t *c, card_kind_t kind, int drum, const char *text)
{
    static const uint32_t bg[] = {0x22282E, 0x1E5A3A, 0x5A1E1E, 0x5A3A10, 0};
    static const uint32_t border[] = {0x444C55, COL_OK, COL_BAD, COL_ACCENT, 0};
    static const uint32_t fg[] = {COL_DIM, COL_OK, COL_BAD, COL_ACCENT, 0xFFFFFF};
    if (kind != c->kind || (kind == CARD_FLASH && drum != c->drum)) {
        uint32_t b = kind == CARD_FLASH ? k_drum_colors[drum] : bg[kind];
        uint32_t br = kind == CARD_FLASH ? k_drum_colors[drum] : border[kind];
        lv_obj_set_style_bg_color(c->box, lv_color_hex(b), 0);
        lv_obj_set_style_border_color(c->box, lv_color_hex(br), 0);
        lv_obj_set_style_text_color(c->state, lv_color_hex(fg[kind]), 0);
        lv_obj_set_style_text_color(c->name, lv_color_hex(kind == CARD_WAIT ? COL_DIM : 0xFFFFFF), 0);
        lv_obj_set_style_text_color(c->side, lv_color_hex(kind == CARD_FLASH ? 0xFFFFFF : COL_DIM), 0);
        c->kind = kind;
        c->drum = drum;
    }
    if (strcmp(text, c->text)) {
        snprintf(c->text, sizeof c->text, "%s", text);
        lv_label_set_text(c->state, c->text);
    }
}

static void home_bar_update(void)
{
    char nb[6];
    int n = hub_link_n_drums();
    uint32_t key = (uint32_t)n;
    for (int i = 0; i < n; i++) {
        key = key * 131u + hub_link_drum_note(i);
    }
    if (key == s_bar_key) {
        return;
    }
    s_bar_key = key;
    for (int i = 0; i < TP_MAX_DRUMS; i++) {
        lv_obj_set_hidden(s_bar_dot[i], i >= n);
        lv_label_set_text(s_bar_lbl[i], tp_note_name(hub_link_drum_note(i), nb));
    }
}

static void home_tick(lv_timer_t *t)
{
    static int div;
    if (lv_screen_active() == s_debug_scr && ++div % (200 / HOME_TICK_MS) == 0) {
        refresh(NULL);                       // the debug screen, 5 times a second
    }
    if (lv_screen_active() != s_home_scr) {
        return;
    }
    hub_link_view_t v;
    hub_link_get_view(&v);
    int64_t now = esp_timer_get_time() / 1000;

    int mounted = hub_usb_mounted();
    if (mounted != s_home_mounted) {
        s_home_mounted = mounted;
        lv_label_set_text(s_home_midi, mounted ? "USB MIDI connected" : "USB MIDI not connected");
        lv_obj_set_style_text_color(s_home_midi, lv_color_hex(mounted ? COL_OK : COL_BAD), 0);
    }
    home_bar_update();

    // A new hit: flash that stick's card.
    if (v.n_recent) {
        const hub_hit_t *h = &v.recent[0];
        if (h->t_ms != s_last_hit_t || h->stick != s_last_hit_stick) {
            bool first = s_last_hit_t == UINT32_MAX;
            s_last_hit_t = h->t_ms;
            s_last_hit_stick = h->stick;
            if (!first && h->side < TP_NUM_STICKS && h->drum < TP_MAX_DRUMS) {
                card_t *c = &s_card[h->side];
                char nb[6];
                c->flash_until = now + HIT_FLASH_MS;
                card_show(c, CARD_FLASH, h->drum, tp_note_name(h->note, nb));
            }
        }
    }

    for (int side = 0; side < TP_NUM_STICKS; side++) {
        card_t *c = &s_card[side];
        if (c->flash_until > now) {
            continue;
        }
        c->flash_until = 0;
        // The slot that says it is this side; a linked one wins.
        const hub_stick_view_t *st = NULL;
        for (int i = 0; i < TP_NUM_STICKS; i++) {
            const hub_stick_view_t *x = &v.stick[i];
            if (x->seen && x->side == side && (!st || (x->linked && !st->linked))) {
                st = x;
            }
        }
        // Battery, from the stick's heartbeat (kept while it's lost).
        int pct = st && st->battery_mv ? tp_battery_percent(st->battery_mv) : -1;
        if (pct != c->batt_pct) {
            c->batt_pct = pct;
            if (pct < 0) {
                lv_label_set_text(c->batt, "");
            } else {
                // Icon in five steps, from the font's built-in symbols.
                const char *icon = pct > 80 ? LV_SYMBOL_BATTERY_FULL : pct > 55 ? LV_SYMBOL_BATTERY_3
                                 : pct > 30 ? LV_SYMBOL_BATTERY_2 : pct > 10 ? LV_SYMBOL_BATTERY_1
                                 : LV_SYMBOL_BATTERY_EMPTY;
                lv_label_set_text_fmt(c->batt, "%s %d%%", icon, pct);
                lv_obj_set_style_text_color(c->batt,
                    lv_color_hex(pct > 20 ? 0xFFFFFF : pct > 10 ? COL_ACCENT : COL_BAD), 0);
            }
        }
        if (!st) {
            card_show(c, CARD_WAIT, 0, "waiting");
        } else if (st->side_clash) {
            card_show(c, CARD_CLASH, 0, "same hand!");
        } else if (!st->linked) {
            card_show(c, CARD_LOST, 0, "lost");
        } else {
            card_show(c, CARD_LINKED, 0, st->home_ms_ago < 3000 ? "ahead set" : "linked");
        }
    }
}

static void open_debug_cb(lv_event_t *e)
{
    refresh(NULL);
    lv_screen_load(s_debug_scr);
}

static void go_home_cb(lv_event_t *e)
{
    lv_screen_load(s_home_scr);
}

static void build_home_screen(void)
{
    lv_obj_t *scr = s_home_scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(scr, lv_color_hex(COL_BG), 0);
    lv_obj_set_scrollable(scr, false);

    lv_obj_t *hd = centered_label(scr, &lv_font_montserrat_28, COL_ACCENT, 4);
    lv_label_set_text(hd, DEVICE_NAME_HUB);
    lv_obj_set_clickable(hd, true);
    lv_obj_add_event_cb(hd, open_debug_cb, LV_EVENT_LONG_PRESSED, NULL);
    s_home_midi = centered_label(scr, &lv_font_montserrat_14, COL_DIM, 40);

    static const char *const names[TP_NUM_STICKS] = {STICK_NAME_L, STICK_NAME_R};
    static const char *const sides[TP_NUM_STICKS] = {"left", "right"};
    for (int i = 0; i < TP_NUM_STICKS; i++) {
        card_t *c = &s_card[i];
        lv_obj_t *b = c->box = lv_obj_create(scr);
        lv_obj_remove_style_all(b);
        lv_obj_set_pos(b, i ? 124 : 8, CARD_Y);
        lv_obj_set_size(b, 108, CARD_H);
        lv_obj_set_style_radius(b, 12, 0);
        lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(b, 2, 0);
        lv_obj_set_clickable(b, false);
        lv_obj_set_scrollable(b, false);
        c->name = lv_label_create(b);
        lv_obj_set_style_text_font(c->name, &lv_font_montserrat_28, 0);
        lv_label_set_text(c->name, names[i]);
        lv_obj_align(c->name, LV_ALIGN_TOP_MID, 0, 8);
        c->side = lv_label_create(b);
        lv_obj_set_style_text_font(c->side, &lv_font_montserrat_14, 0);
        lv_label_set_text(c->side, sides[i]);
        lv_obj_align(c->side, LV_ALIGN_TOP_MID, 0, 42);
        c->batt = lv_label_create(b);
        lv_obj_set_style_text_font(c->batt, &lv_font_montserrat_14, 0);
        lv_label_set_text(c->batt, "");
        lv_obj_align(c->batt, LV_ALIGN_TOP_MID, 0, 60);
        c->batt_pct = -1;
        c->state = lv_label_create(b);
        lv_obj_set_style_text_font(c->state, &lv_font_montserrat_20, 0);
        lv_label_set_text(c->state, "");
        lv_obj_align(c->state, LV_ALIGN_BOTTOM_MID, 0, -8);
        c->kind = -1;
        c->text[0] = 1;                       // force the first set
        card_show(c, CARD_WAIT, 0, "waiting");
    }

    lv_obj_t *bar = s_bar = lv_button_create(scr);
    lv_obj_set_pos(bar, 8, BAR_Y);
    lv_obj_set_size(bar, 224, BAR_H);
    lv_obj_set_style_radius(bar, 12, 0);
    lv_obj_set_style_shadow_width(bar, 0, 0);
    lv_obj_set_style_bg_color(bar, lv_color_hex(0x2A3440), 0);
    lv_obj_set_flex_flow(bar, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(bar, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(bar, 8, 0);
    lv_obj_set_scrollable(bar, false);
    lv_obj_add_event_cb(bar, open_drums_cb, LV_EVENT_CLICKED, NULL);
    for (int i = 0; i < TP_MAX_DRUMS; i++) {
        lv_obj_t *d = s_bar_dot[i] = lv_obj_create(bar);
        lv_obj_remove_style_all(d);
        lv_obj_set_size(d, 40, 40);
        lv_obj_set_style_radius(d, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_opa(d, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(d, lv_color_hex(k_drum_colors[i]), 0);
        lv_obj_set_clickable(d, false);       // taps go to the bar
        s_bar_lbl[i] = lv_label_create(d);
        lv_obj_set_style_text_font(s_bar_lbl[i], &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(s_bar_lbl[i], lv_color_hex(0xFFFFFF), 0);
        lv_obj_center(s_bar_lbl[i]);
    }
    home_bar_update();
}

static void build_ui(void)
{
    // Debug screen: link stats as text (tap: back home).
    lv_obj_t *scr = s_debug_scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, lv_color_hex(COL_BG), 0);
    lv_obj_set_scrollable(scr, false);

    lv_obj_t *title = label(scr, &lv_font_montserrat_20, COL_ACCENT, 4);
    lv_label_set_text(title, DEVICE_NAME_HUB);
    s_midi = label(scr, &lv_font_montserrat_14, COL_DIM, 30);
    for (int i = 0; i < TP_NUM_STICKS; i++) {
        s_stick_lbl[i] = label(scr, &lv_font_montserrat_14, COL_DIM, 52 + i * 20);
    }
    s_lat = label(scr, &lv_font_montserrat_14, COL_TEXT, 98);
    s_drums_lbl = label(scr, &lv_font_montserrat_14, COL_ACCENT, 136);
    s_hits = label(scr, &lv_font_montserrat_14, COL_DIM, 160);
    lv_obj_add_event_cb(scr, go_home_cb, LV_EVENT_CLICKED, NULL);
    build_drums_screen();
    build_touch_test();
    build_home_screen();
    build_notice();

    refresh(NULL);
    home_tick(NULL);
    lv_timer_create(home_tick, HOME_TICK_MS, NULL);
    lv_screen_load(s_home_scr);
}

// Touch is a nice-to-have: if it fails the status screen still works, and the
// drum set can be changed from the console (`drums`, `tune`).
static void touch_start(lv_display_t *disp)
{
    i2c_master_bus_config_t bus_cfg = {
        .i2c_port = TP_I2C_PORT,
        .sda_io_num = PIN_I2C_SDA,
        .scl_io_num = PIN_I2C_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = 1,
    };
    i2c_master_bus_handle_t bus;
    esp_err_t err = i2c_new_master_bus(&bus_cfg, &bus);
    esp_lcd_panel_io_handle_t io = NULL;
    if (err == ESP_OK) {
        esp_lcd_panel_io_i2c_config_t io_cfg = {
            .dev_addr = ESP_LCD_TOUCH_IO_I2C_CST816S_ADDRESS,
            .scl_speed_hz = TP_I2C_HZ,
            .control_phase_bytes = 1,
            .dc_bit_offset = 0,
            .lcd_cmd_bits = 8,
            .lcd_param_bits = 0,
            .flags.disable_control_phase = 1,
        };
        err = esp_lcd_new_panel_io_i2c(bus, &io_cfg, &io);
    }
    esp_lcd_touch_handle_t tp = NULL;
    if (err == ESP_OK) {
        esp_lcd_touch_config_t tp_cfg = {
            .x_max = LCD_W,
            .y_max = LCD_H,
            .rst_gpio_num = PIN_TP_RST,
            .int_gpio_num = PIN_TP_INT,
        };
        err = esp_lcd_touch_new_i2c_cst816s(io, &tp_cfg, &tp);
    }
    if (err == ESP_OK) {
        const lvgl_port_touch_cfg_t touch_cfg = {.disp = disp, .handle = tp};
        s_touch = lvgl_port_add_touch(&touch_cfg);
        if (!s_touch) {
            err = ESP_FAIL;
        }
    }
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "touch on (CST816S)");
    } else {
        ESP_LOGE(TAG, "touch failed: %s", esp_err_to_name(err));
    }
}

esp_err_t hub_display_start(void)
{
    spi_bus_config_t bus = {
        .sclk_io_num = PIN_LCD_CLK,
        .mosi_io_num = PIN_LCD_MOSI,
        .miso_io_num = GPIO_NUM_NC,
        .quadwp_io_num = GPIO_NUM_NC,
        .quadhd_io_num = GPIO_NUM_NC,
        .max_transfer_sz = LCD_W * 40 * sizeof(uint16_t),
    };
    ESP_RETURN_ON_ERROR(spi_bus_initialize(LCD_HOST, &bus, SPI_DMA_CH_AUTO), TAG, "spi bus");

    esp_lcd_panel_io_handle_t io;
    esp_lcd_panel_io_spi_config_t io_cfg = {
        .cs_gpio_num = PIN_LCD_CS,
        .dc_gpio_num = PIN_LCD_DC,
        .spi_mode = LCD_SPI_MODE,
        .pclk_hz = LCD_PCLK_HZ,
        .trans_queue_depth = 10,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_spi(LCD_HOST, &io_cfg, &io), TAG, "panel io");

    esp_lcd_panel_handle_t panel;
    esp_lcd_panel_dev_config_t panel_cfg = {
        .reset_gpio_num = PIN_LCD_RST,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_st7789(io, &panel_cfg, &panel), TAG, "st7789");
    esp_lcd_panel_reset(panel);
    esp_lcd_panel_init(panel);
    esp_lcd_panel_invert_color(panel, true);
    esp_lcd_panel_disp_on_off(panel, true);

    lvgl_port_cfg_t port_cfg = ESP_LVGL_PORT_INIT_CONFIG();
    port_cfg.task_priority = 3;           // well below the link task
    port_cfg.task_affinity = 0;           // the link task runs on core 1
    ESP_RETURN_ON_ERROR(lvgl_port_init(&port_cfg), TAG, "lvgl port");

    lvgl_port_display_cfg_t disp_cfg = {
        .io_handle = io,
        .panel_handle = panel,
        .buffer_size = LCD_W * 40,
        .double_buffer = true,
        .hres = LCD_W,
        .vres = LCD_H,
        .color_format = LV_COLOR_FORMAT_RGB565,
        .flags = {.buff_dma = true, .swap_bytes = true},
    };
    lv_display_t *disp = lvgl_port_add_disp(&disp_cfg);
    ESP_RETURN_ON_FALSE(disp, ESP_FAIL, TAG, "lvgl display");

    touch_start(disp);

    lvgl_port_lock(0);
    build_ui();
    lvgl_port_unlock();

    gpio_set_level(PIN_LCD_BL, 1);
    ESP_LOGI(TAG, "status screen on");
    return ESP_OK;
}
