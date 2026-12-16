#include "ui.h"

#include <stdio.h>

#include "battery.h"
#include "display.h"
#include "esp_timer.h"
#include "imu.h"
#include "lvgl.h"
#include "radio.h"
#include "settings.h"
#include "timpenny.h"
#include "touch.h"
#include "tp_hitdet.h"
#include "tp_proto.h"

#define POLL_MS         30
#define FLASH_MS        90       // full-screen flash after a hit
#define TOAST_MS        2500
#define DAMP_TOAST_MS   1200
#define LINK_EVERY_MS   250
#define BATT_EVERY_MS   5000
#define UNLOCK_HOLD_MS  2000     // lying flat + finger down this long opens setup
#define UNLOCK_SHOW_MS  300      // show the progress bar after this much holding
#define SETUP_IDLE_MS   30000    // setup closes by itself after this long untouched
#define PICK_MS         6000     // power-on picker starts playing after this long untouched

#define COL_BG          lv_color_hex(0x000000)
#define COL_TEXT        lv_color_hex(0xFFFFFF)
#define COL_DIM         lv_color_hex(0x8A8A8A)
#define COL_OK          lv_color_hex(0x3CCB5A)
#define COL_WARN        lv_color_hex(0xFFA028)
#define COL_BAD         lv_color_hex(0xFF4040)
#define COL_BTN         lv_color_hex(0x2A2A2A)
#define COL_SEL         lv_color_hex(0x2F6FD6)

// Drum names: the Hub's defaults until its beacon brings the drum set.
static char s_drum_names[TP_DET_MAX_DRUMS][6];
static const uint32_t k_drum_colors[TP_DET_MAX_DRUMS] = TP_DRUM_COLORS;

typedef enum { UI_PICK, UI_PLAY, UI_SETUP } ui_state_t;
static ui_state_t s_state = UI_PICK;

// Play screen
static lv_obj_t *s_play, *s_name, *s_sub, *s_link, *s_batt, *s_mode;
static lv_obj_t *s_drum_box, *s_drum, *s_drum_info, *s_vel;
static lv_obj_t *s_toast, *s_hold, *s_flash;
static lv_obj_t *s_unlock, *s_unlock_bar;
// Setup screen
static lv_obj_t *s_setup, *s_set_side[2], *s_set_mode[2], *s_set_sens;
// Power-on picker
static lv_obj_t *s_pick, *s_pick_side[2], *s_pick_count;
static uint8_t s_pick_choice;

static volatile uint32_t s_home_req;
static volatile int64_t s_stress_until_ms;
static volatile int64_t s_blink_until_ms;
static volatile uint32_t s_mem_pct, s_mem_max, s_mem_total;

void ui_mem(uint32_t *used_pct, uint32_t *max_used_bytes, uint32_t *total_bytes)
{
    *used_pct = s_mem_pct;
    *max_used_bytes = s_mem_max;
    *total_bytes = s_mem_total;
}

// Touch, as last read (LVGL task only).
static struct {
    bool down;
    int64_t down_since, last_touch;
    bool wait_release;         // ignore this touch: it's the one that unlocked
} s_touch;

// Last shown state: labels are only touched when something changed, since
// every change redraws the whole screen (display.c).
static struct {
    uint32_t hit_count;
    int drum, vel, mode, link, calibrated, side, batt_mv, pick_left;
    int64_t flash_until, toast_until, next_link, next_batt, pick_until;
    uint32_t home_seen, damp_seen;
    uint64_t drum_set;         // n and notes as last applied from the Hub
    int hub_n;
} s_st = {.drum = -1, .vel = -1, .mode = -1, .link = -1, .calibrated = -1, .side = -1,
          .batt_mv = -1, .pick_left = -1};

void ui_notify_home(void)
{
    s_home_req++;
}

void ui_blink(uint32_t seconds)
{
    s_blink_until_ms = esp_timer_get_time() / 1000 + seconds * 1000LL;
}

void ui_stress(uint32_t seconds)
{
    s_stress_until_ms = esp_timer_get_time() / 1000 + seconds * 1000LL;
}

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

// ------------------------------------------------------------------ widgets

static lv_obj_t *label(lv_obj_t *parent, const lv_font_t *font, lv_color_t color, int y)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, color, 0);
    lv_obj_set_width(l, DISPLAY_W);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_pos(l, 0, y);
    lv_label_set_text(l, "");
    return l;
}

static lv_obj_t *panel(lv_obj_t *parent, lv_color_t bg)
{
    lv_obj_t *p = lv_obj_create(parent);
    lv_obj_remove_style_all(p);
    lv_obj_set_size(p, DISPLAY_W, DISPLAY_H);
    lv_obj_set_style_bg_color(p, bg, 0);
    lv_obj_set_style_bg_opa(p, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(p, false);
    return p;
}

static lv_obj_t *button(lv_obj_t *parent, const char *text, int x, int y, int w, int h,
                        lv_event_cb_t cb, intptr_t arg)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_set_pos(b, x, y);
    lv_obj_set_size(b, w, h);
    lv_obj_set_style_bg_color(b, COL_BTN, 0);
    lv_obj_set_style_radius(b, 10, 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_t *l = lv_label_create(b);
    lv_obj_set_style_text_font(l, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(l, COL_TEXT, 0);
    lv_label_set_text(l, text);
    lv_obj_center(l);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, (void *)arg);
    return b;
}

static void select(lv_obj_t *b, bool on)
{
    lv_obj_set_style_bg_color(b, on ? COL_SEL : COL_BTN, 0);
}

static void show(lv_obj_t *o, bool on)
{
    if (on == lv_obj_is_hidden(o)) {        // only on a change: each one redraws the screen
        lv_obj_set_hidden(o, !on);
    }
}

// ------------------------------------------------------------------ states

static void refresh_setup(void)
{
    uint8_t side = settings_side(), mode = settings_mode();
    select(s_set_side[0], side == 0);
    select(s_set_side[1], side == 1);
    select(s_set_mode[0], mode == TP_DET_MODE_PAD);
    select(s_set_mode[1], mode == TP_DET_MODE_AIR);
    lv_label_set_text_fmt(s_set_sens, "%u", settings_sensitivity());
}

static void go(ui_state_t st)
{
    s_state = st;
    show(s_pick, st == UI_PICK);
    show(s_setup, st == UI_SETUP);
    show(s_play, st == UI_PLAY);
    show(s_unlock, false);
    if (st == UI_SETUP) {
        refresh_setup();
        s_touch.last_touch = now_ms();
    }
}

static void on_set_side(lv_event_t *e)
{
    settings_set_side((uint8_t)(intptr_t)lv_event_get_user_data(e));
    refresh_setup();
}

static void on_set_mode(lv_event_t *e)
{
    settings_set_mode((uint8_t)(intptr_t)lv_event_get_user_data(e));
    settings_apply_detector(imu_det_cfg());
    refresh_setup();
}

static void on_set_sens(lv_event_t *e)
{
    int level = settings_sensitivity() + (int)(intptr_t)lv_event_get_user_data(e);
    if (level >= SETTINGS_SENS_MIN && level <= SETTINGS_SENS_MAX) {
        settings_set_sensitivity((uint8_t)level);
        settings_apply_detector(imu_det_cfg());
        refresh_setup();
    }
}

static void on_done(lv_event_t *e)
{
    go(UI_PLAY);
}

static void pick_select(uint8_t side)
{
    s_pick_choice = side;
    select(s_pick_side[0], side == 0);
    select(s_pick_side[1], side == 1);
}

static void on_pick_side(lv_event_t *e)
{
    pick_select((uint8_t)(intptr_t)lv_event_get_user_data(e));
}

static void pick_finish(void)
{
    if (s_pick_choice != settings_side()) {
        settings_set_side(s_pick_choice);       // saved: next power-on starts from it
    }
    go(UI_PLAY);
}

static void on_pick_start(lv_event_t *e)
{
    pick_finish();
}

// ------------------------------------------------------------------ touch

// LVGL's pointer. While playing the screen is locked: LVGL only ever sees
// "released", and the panel isn't even read unless the stick lies flat and
// still (a palm covers the screen while playing).
static void touch_cb(lv_indev_t *indev, lv_indev_data_t *data)
{
    uint16_t x = 0, y = 0;
    bool need = s_state != UI_PLAY || imu_flat_still();
    bool down = need && touch_read(&x, &y);
    int64_t now = now_ms();
    if (down && !s_touch.down) {
        s_touch.down_since = now;
    }
    s_touch.down = down;
    if (down) {
        s_touch.last_touch = now;
    } else {
        s_touch.wait_release = false;
    }
    data->state = (down && s_state != UI_PLAY && !s_touch.wait_release) ? LV_INDEV_STATE_PRESSED
                                                                         : LV_INDEV_STATE_RELEASED;
    data->point.x = x;
    data->point.y = y;
}

static void poll_unlock(int64_t now)
{
    bool holding = s_touch.down && imu_flat_still();
    int64_t held = holding ? now - s_touch.down_since : 0;
    if (held >= UNLOCK_HOLD_MS) {
        s_touch.wait_release = true;        // the unlocking finger mustn't press a button
        go(UI_SETUP);
        return;
    }
    show(s_unlock, held >= UNLOCK_SHOW_MS);
    if (held >= UNLOCK_SHOW_MS) {
        int pct = (int)(held * 100 / UNLOCK_HOLD_MS);
        if (pct / 10 != lv_bar_get_value(s_unlock_bar) / 10) {   // redraw in 10 % steps
            lv_bar_set_value(s_unlock_bar, pct, LV_ANIM_OFF);
        }
    }
}

// ------------------------------------------------------------------ play screen

static void set_drum(int drum, int n_drums)
{
    lv_label_set_text(s_drum, s_drum_names[drum]);
    lv_obj_set_style_bg_color(s_drum_box, lv_color_hex(k_drum_colors[drum]), 0);
    lv_label_set_text_fmt(s_drum_info, "drum %d of %d", drum + 1, n_drums);
}

// The Hub's drum set: names on the badge, and the detector's drum count (only
// when the Hub's count changes, so a `det n_drums` test stays until then).
static void poll_drum_set(void)
{
    uint8_t notes[4];
    uint8_t n = radio_drum_set(notes);
    if (n < TP_MIN_DRUMS || n > TP_DET_MAX_DRUMS) {
        return;
    }
    uint64_t key = (uint64_t)n << 32 | (uint32_t)notes[0] | (uint32_t)notes[1] << 8 |
                   (uint32_t)notes[2] << 16 | (uint32_t)notes[3] << 24;
    if (key == s_st.drum_set) {
        return;
    }
    s_st.drum_set = key;
    tp_det_cfg_t *cfg = imu_det_cfg();
    if (n != s_st.hub_n) {
        s_st.hub_n = n;
        tp_det_set_drum_count(cfg, n);
    }
    for (int i = 0; i < TP_DET_MAX_DRUMS; i++) {
        tp_note_name(notes[i], s_drum_names[i]);
    }
    if (s_st.drum >= cfg->n_drums) {
        s_st.drum = -1;
        lv_label_set_text(s_drum, "--");
        lv_obj_set_style_bg_color(s_drum_box, lv_color_hex(0x303030), 0);
        lv_label_set_text_fmt(s_drum_info, "%d drums", cfg->n_drums);
    } else if (s_st.drum >= 0) {
        set_drum(s_st.drum, cfg->n_drums);
    } else {
        lv_label_set_text_fmt(s_drum_info, "%d drums", cfg->n_drums);
    }
}

static void poll(lv_timer_t *t)
{
    int64_t now = now_ms();
    const tp_det_cfg_t *cfg = imu_det_cfg();

    imu_last_hit_t h = imu_last_hit();
    bool new_hit = h.count != s_st.hit_count;
    if (new_hit && s_state != UI_PLAY) {
        // Playing started: the picker or setup gets out of the way.
        if (s_state == UI_PICK) {
            pick_finish();
        } else {
            go(UI_PLAY);
        }
    }

    if (s_state == UI_PICK) {
        if (s_touch.down) {
            s_st.pick_until = now + PICK_MS;
        }
        int left = (int)((s_st.pick_until - now + 999) / 1000);
        if (left <= 0) {
            pick_finish();
        } else if (left != s_st.pick_left) {
            s_st.pick_left = left;
            lv_label_set_text_fmt(s_pick_count, "starting in %d s", left);
        }
    } else if (s_state == UI_SETUP) {
        if (now - s_touch.last_touch > SETUP_IDLE_MS) {
            go(UI_PLAY);
        }
    } else {
        poll_unlock(now);
    }

    poll_drum_set();

    int side = settings_side();
    if (side != s_st.side) {
        s_st.side = side;
        lv_label_set_text(s_name, settings_stick_name());
        // Montserrat has ASCII only (no middle dot).
        lv_label_set_text_fmt(s_sub, "%s hand - %s", side ? "right" : "left",
                              settings_instrument_name(settings_instrument()));
    }

    int cal = imu_det_calibrated();
    if (cal != s_st.calibrated) {
        s_st.calibrated = cal;
        show(s_hold, !cal);
    }

    if (cfg->mode != s_st.mode) {
        s_st.mode = cfg->mode;
        lv_label_set_text_fmt(s_mode, "%s mode", cfg->mode == TP_DET_MODE_AIR ? "air" : "pad");
    }

    if (new_hit) {
        s_st.hit_count = h.count;
        int drum = h.drum < TP_DET_MAX_DRUMS ? h.drum : 0;
        if (drum != s_st.drum) {
            s_st.drum = drum;
            set_drum(drum, cfg->n_drums);
        }
        if (h.velocity != s_st.vel) {
            s_st.vel = h.velocity;
            lv_label_set_text_fmt(s_vel, "velocity %d", h.velocity);
        }
        lv_obj_set_style_bg_color(s_flash, lv_color_hex(k_drum_colors[drum]), 0);
        show(s_flash, true);
        s_st.flash_until = now + FLASH_MS;
    } else if (s_st.flash_until && now >= s_st.flash_until) {
        s_st.flash_until = 0;
        show(s_flash, false);
    }

    if (now < s_stress_until_ms) {          // test: alternate every poll
        show(s_flash, lv_obj_is_hidden(s_flash));
        s_st.flash_until = now + FLASH_MS;
    } else if (now < s_blink_until_ms) {    // test: white for half of every second
        bool on = (now / 500) % 2 == 0;
        if (on && lv_obj_is_hidden(s_flash)) {
            lv_obj_set_style_bg_color(s_flash, COL_TEXT, 0);   // only on a change: it redraws
        }
        show(s_flash, on);
        s_st.flash_until = now + FLASH_MS;
    }

    imu_last_hit_t dmp = imu_last_damp();
    if (s_home_req != s_st.home_seen) {
        s_st.home_seen = s_home_req;
        lv_label_set_text(s_toast, "straight ahead set");
        show(s_toast, true);
        s_st.toast_until = now + TOAST_MS;
    } else if (dmp.count != s_st.damp_seen) {
        s_st.damp_seen = dmp.count;
        lv_label_set_text_fmt(s_toast, "damp %s", s_drum_names[dmp.drum < TP_DET_MAX_DRUMS ? dmp.drum : 0]);
        show(s_toast, true);
        s_st.toast_until = now + DAMP_TOAST_MS;
    } else if (s_st.toast_until && now >= s_st.toast_until) {
        s_st.toast_until = 0;
        show(s_toast, false);
    }

    if (now >= s_st.next_link) {
        s_st.next_link = now + LINK_EVERY_MS;
        int link = radio_link();
        if (link != s_st.link) {
            s_st.link = link;
            static const char *const txt[] = {"looking for Hub", "Hub linked", "Hub lost"};
            lv_color_t col[] = {COL_WARN, COL_OK, COL_BAD};
            lv_label_set_text(s_link, txt[link]);
            lv_obj_set_style_text_color(s_link, col[link], 0);
        }
    }

    if (now >= s_st.next_batt) {
        s_st.next_batt = now + BATT_EVERY_MS;
        lv_mem_monitor_t m;
        lv_mem_monitor(&m);
        s_mem_pct = m.used_pct;
        s_mem_max = m.max_used;
        s_mem_total = (uint32_t)m.total_size;
        int mv = battery_mv();
        if (mv / 20 != s_st.batt_mv / 20) {      // ignore ADC noise below 20 mV
            s_st.batt_mv = mv;
            uint8_t pct = battery_percent((uint16_t)mv);
            lv_label_set_text_fmt(s_batt, "battery %d%%  %d.%02d V", pct, mv / 1000, (mv % 1000) / 10);
            lv_obj_set_style_text_color(s_batt, pct > 20 ? COL_DIM : pct > 10 ? COL_WARN : COL_BAD, 0);
        }
    }
}

// ------------------------------------------------------------------ build

static void create_play(lv_obj_t *scr)
{
    s_play = panel(scr, COL_BG);
    s_name = label(s_play, &lv_font_montserrat_48, COL_TEXT, 24);
    s_sub = label(s_play, &lv_font_montserrat_14, COL_DIM, 88);
    s_link = label(s_play, &lv_font_montserrat_20, COL_WARN, 130);
    s_batt = label(s_play, &lv_font_montserrat_14, COL_DIM, 162);

    s_drum_box = lv_obj_create(s_play);
    lv_obj_remove_style_all(s_drum_box);
    lv_obj_set_size(s_drum_box, 140, 140);
    lv_obj_set_pos(s_drum_box, (DISPLAY_W - 140) / 2, 230);
    lv_obj_set_style_radius(s_drum_box, 70, 0);
    lv_obj_set_style_bg_opa(s_drum_box, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(s_drum_box, lv_color_hex(0x303030), 0);
    s_drum = lv_label_create(s_drum_box);
    lv_obj_set_style_text_font(s_drum, &lv_font_montserrat_48, 0);
    lv_obj_set_style_text_color(s_drum, COL_TEXT, 0);
    lv_obj_center(s_drum);
    lv_label_set_text(s_drum, "--");
    s_drum_info = label(s_play, &lv_font_montserrat_20, COL_TEXT, 390);
    lv_label_set_text(s_drum_info, "no hits yet");
    s_vel = label(s_play, &lv_font_montserrat_14, COL_DIM, 422);

    s_mode = label(s_play, &lv_font_montserrat_20, COL_TEXT, 470);
    s_toast = label(s_play, &lv_font_montserrat_20, COL_WARN, 505);
    lv_label_set_text(s_toast, "straight ahead set");
    show(s_toast, false);
    lv_obj_t *hint = label(s_play, &lv_font_montserrat_14, COL_DIM, 548);
    lv_label_set_text(hint, "hold BOOT 1 s:\nstraight ahead = here\n\nsetup: lay flat,\nhold screen 2 s");

    // Unlock progress, shown while a finger holds the flat screen.
    s_unlock = panel(s_play, lv_color_hex(0x101010));
    lv_obj_t *u = label(s_unlock, &lv_font_montserrat_20, COL_TEXT, 260);
    lv_label_set_text(u, "keep holding\nfor setup");
    s_unlock_bar = lv_bar_create(s_unlock);
    lv_obj_set_size(s_unlock_bar, 140, 16);
    lv_obj_set_pos(s_unlock_bar, (DISPLAY_W - 140) / 2, 330);
    lv_bar_set_range(s_unlock_bar, 0, 100);
    show(s_unlock, false);

    // "Hold still": hits are off until the stick has been still for 1 s.
    s_hold = panel(s_play, lv_color_hex(0x10204A));
    lv_obj_t *h1 = label(s_hold, &lv_font_montserrat_28, COL_TEXT, 250);
    lv_label_set_text(h1, "Hold still");
    lv_obj_t *h2 = label(s_hold, &lv_font_montserrat_14, COL_TEXT, 300);
    lv_label_set_text(h2, "lay the stick down\nfor a moment,\npointing straight ahead");

    s_flash = panel(s_play, COL_TEXT);
    show(s_flash, false);
}

static void create_setup(lv_obj_t *scr)
{
    const int x = 11, w = DISPLAY_W - 2 * x;
    s_setup = panel(scr, COL_BG);
    lv_label_set_text(label(s_setup, &lv_font_montserrat_28, COL_TEXT, 14), "Setup");

    lv_label_set_text(label(s_setup, &lv_font_montserrat_14, COL_DIM, 62), "Hand");
    s_set_side[0] = button(s_setup, "Left - Tim", x, 82, w, 46, on_set_side, 0);
    s_set_side[1] = button(s_setup, "Right - Penny", x, 136, w, 46, on_set_side, 1);

    lv_label_set_text(label(s_setup, &lv_font_montserrat_14, COL_DIM, 198), "Mode");
    s_set_mode[0] = button(s_setup, "Pad", x, 218, (w - 8) / 2, 46, on_set_mode, TP_DET_MODE_PAD);
    s_set_mode[1] = button(s_setup, "Air", x + (w + 8) / 2, 218, (w - 8) / 2, 46, on_set_mode, TP_DET_MODE_AIR);

    lv_label_set_text(label(s_setup, &lv_font_montserrat_14, COL_DIM, 280), "Sensitivity");
    button(s_setup, "-", x, 300, 50, 50, on_set_sens, -1);
    button(s_setup, "+", DISPLAY_W - x - 50, 300, 50, 50, on_set_sens, +1);
    s_set_sens = label(s_setup, &lv_font_montserrat_28, COL_TEXT, 310);
    lv_label_set_text(label(s_setup, &lv_font_montserrat_14, COL_DIM, 360),
                      "1 = hard strokes only\n5 = lightest touch");

    lv_label_set_text_fmt(label(s_setup, &lv_font_montserrat_14, COL_DIM, 430), "instrument: %s",
                          settings_instrument_name(settings_instrument()));

    button(s_setup, "Done", x, 520, w, 60, on_done, 0);
    lv_label_set_text(label(s_setup, &lv_font_montserrat_14, COL_DIM, 596), "playing locks it again");
    show(s_setup, false);
}

static void create_pick(lv_obj_t *scr)
{
    const int x = 11, w = DISPLAY_W - 2 * x;
    s_pick = panel(scr, COL_BG);
    lv_label_set_text(label(s_pick, &lv_font_montserrat_28, COL_TEXT, 24), PROJECT_NAME);

    lv_label_set_text(label(s_pick, &lv_font_montserrat_14, COL_DIM, 90), "Instrument");
    lv_obj_t *inst = button(s_pick, "Timpani", x, 110, w, 46, on_pick_start, 0);
    lv_obj_remove_event_cb(inst, on_pick_start);    // the only one so far: shown chosen
    select(inst, true);

    lv_label_set_text(label(s_pick, &lv_font_montserrat_14, COL_DIM, 190), "Which hand?");
    s_pick_side[0] = button(s_pick, "Left - Tim", x, 210, w, 46, on_pick_side, 0);
    s_pick_side[1] = button(s_pick, "Right - Penny", x, 264, w, 46, on_pick_side, 1);
    pick_select(settings_side());

    button(s_pick, "Start", x, 400, w, 60, on_pick_start, 0);
    s_pick_count = label(s_pick, &lv_font_montserrat_14, COL_DIM, 474);
}

void ui_create(void)
{
    lv_obj_t *scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, COL_BG, 0);
    lv_obj_set_scrollable(scr, false);

    if (touch_init() != ESP_OK) {
        LV_LOG_WARN("touch init failed");
    }
    lv_indev_t *indev = lv_indev_create();
    lv_indev_set_type(indev, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(indev, touch_cb);

    static const uint8_t def_notes[TP_MAX_DRUMS] = TP_DEFAULT_DRUM_NOTES;
    for (int i = 0; i < TP_DET_MAX_DRUMS; i++) {
        tp_note_name(def_notes[i], s_drum_names[i]);
    }
    create_play(scr);
    create_setup(scr);
    create_pick(scr);
    s_st.pick_until = now_ms() + PICK_MS;
    go(UI_PICK);

    lv_timer_create(poll, POLL_MS, NULL);
    poll(NULL);
}
