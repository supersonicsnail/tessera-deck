/* The panel's geometry, fonts and small widget helpers, shared by every screen. */
#pragma once
#include "ui_palette.h"
#include <Arduino.h>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <lvgl.h>
/* Big tables that are not on any hot path go to PSRAM (EXT_RAM_BSS_ATTR, zero-initialised only): internal RAM is
 * where the draw stripes and the console task's stack must fit. When it ran out (the page cache added 36 KB here),
 * that stack landed in the slow RTC RAM and the console, so the host link, ran about 25 times slower. */
#if __has_include("esp_attr.h")
#include "esp_attr.h"
#endif
#ifndef EXT_RAM_BSS_ATTR
#define EXT_RAM_BSS_ATTR
#endif

extern const lv_font_t fq_font_dejavu_16, fq_font_dejavu_20, fq_font_dejavu_24, fq_font_dejavu_28, fq_font_dejavu_30,
    fq_font_dejavu_34;
extern const lv_font_t fq_font_dejavu_bold_20, fq_font_dejavu_bold_24, fq_font_dejavu_bold_28, fq_font_dejavu_bold_30,
    fq_font_dejavu_bold_34;
extern const lv_font_t fq_font_dejavu_bold_40, fq_font_dejavu_bold_50, fq_font_montserrat_60;

namespace ui {
using namespace ui_palette;

/* The screen is 1280 x 800 (the Waveshare 10.1", turned to landscape): the rail on the left, and beside it each
 * screen's header line and body, `Pad` from the sides and `Top` from the edges. */
constexpr int W = 1280, H = 800, Rail = 104, Pad = 28, Top = 18, HeadH = 58;
constexpr int ContentW = W - Rail - 2 * Pad, BodyY = Top + HeadH, BodyH = H - BodyY - Top;
constexpr int HeadButtonH = 48, HeadButtonY = 20, BackW = 58; /* the round buttons in a header */
/* The host pings every second; three missed pings mean nobody runs the keys. */
constexpr int64_t HostTimeoutMs = 3500;

/* ---- Values ---- */
inline bool due(uint32_t at) { return static_cast<int32_t>(millis() - at) >= 0; }
/* FNV-1a, to see whether what a row or a picture shows has changed. */
struct Hash {
    uint32_t value = 2166136261u;
    void add(uint32_t v) { value = (value ^ v) * 16777619u; }
    void text(const char *c) {
        for (; *c; ++c) add(static_cast<uint8_t>(*c));
    }
};
uint32_t mix(uint32_t from, uint32_t to, float t);
uint32_t sweep(float t); /* the brand gradient: mint -> cyan -> purple, t in 0..1 */
bool host_linked();
bool can_send(); /* unlocked, and a PC is there to hear it */
/* A line for the PC. The model drops one that is too long, so half a line is never sent. */
__attribute__((format(printf, 1, 2))) void send(const char *format, ...);
void title_case(const char *in, char *out, size_t size);

/* ---- Widgets ---- */
void init_styles();
extern lv_style_t flat_style, key_down_style;
void flat(lv_obj_t *object, uint32_t color);
const char *map_check_glyph(const char *s, char *buf, size_t size);
/* One line that ends in dots when it is too long. */
lv_obj_t *label(lv_obj_t *parent, const char *value, int x, int y, int width, const lv_font_t *font, uint32_t color);
lv_obj_t *centered(lv_obj_t *label);
lv_obj_t *right_aligned(lv_obj_t *label);
/* The label in the middle of a button. */
lv_obj_t *caption(lv_obj_t *button, const char *text, int width, const lv_font_t *font, uint32_t color);
/* In the middle of an area whose cards the PC has not sent yet. */
lv_obj_t *empty_note(lv_obj_t *area, const char *text, int y);
/* A plain surface that touches pass through. */
lv_obj_t *box(lv_obj_t *parent, int x, int y, int w, int h, int radius, uint32_t color);
lv_obj_t *clear_box(lv_obj_t *parent, int x, int y, int w, int h);
lv_obj_t *button(lv_obj_t *parent, int x, int y, int w, int h, int radius, uint32_t color, lv_event_cb_t clicked,
                 int data = 0);
void border(lv_obj_t *object, int width, uint32_t color);
/* A pill with an icon, or with words when there is no icon. */
lv_obj_t *pill(lv_obj_t *parent, int x, int y, int w, int h, const char *icon, const char *text, lv_event_cb_t clicked,
               int data = 0);
void arrow_look(lv_obj_t *pill, bool live);
lv_obj_t *back_button(lv_obj_t *parent, lv_event_cb_t clicked);
const lv_font_t *lucide(int px = 60);
/* A Lucide icon centred on (cx, cy) and drawn `px` high; none for a name that is not one. */
lv_obj_t *glyph(lv_obj_t *parent, const char *name, int cx, int cy, int px, uint32_t color);
lv_obj_t *make_ring(lv_obj_t *parent, int size, int width, uint32_t track, uint32_t fill, int value);
/* Title on the left, a one-line summary on the right. */
void head(lv_obj_t *parent, const char *title, lv_obj_t **summary);
int head_text_y(const lv_font_t *font); /* centred on the header's buttons */
void set_text(lv_obj_t *shown, const char *text);
/* Set a color only when it differs: LVGL redraws the object on every set, even to the same value. */
void set_color(lv_obj_t *object, lv_style_prop_t prop, uint32_t hex, lv_style_selector_t selector = 0);
inline void set_text_color(lv_obj_t *object, uint32_t hex) { set_color(object, LV_STYLE_TEXT_COLOR, hex); }
inline void set_bg(lv_obj_t *object, uint32_t hex) { set_color(object, LV_STYLE_BG_COLOR, hex); }
inline void pressed_bg(lv_obj_t *object, uint32_t hex) {
    lv_obj_set_style_bg_color(object, lv_color_hex(hex), LV_STATE_PRESSED);
}
int ascent(lv_obj_t *shown); /* from a label's top to its baseline */
void align_baseline(lv_obj_t *shown, lv_obj_t *to);
lv_point_t text_size(const char *text, const lv_font_t *font); /* on one line */
/* Lets a label wrap up to `lines` lines, the last of them ending in dots; returns its height. */
int wrap_label(lv_obj_t *shown, int lines);

/* A vertical fader in a card: the zone takes the touch, the fill and the knob follow the level. */
struct Fader {
    lv_obj_t *zone = nullptr, *fill = nullptr, *knob = nullptr;
    int height = 0, knob_h = 0;
};
Fader make_fader(lv_obj_t *card, int card_w, int y, int zone_w, int height, int knob_h, uint32_t color);
void move_fader(const Fader &fader, int level, int most);
int fader_level(const Fader &fader, int most); /* where the finger is */

/* ---- Events ---- */
inline int slot_of(lv_event_t *event) {
    return static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(event)));
}
inline void *slot_data(int slot) { return reinterpret_cast<void *>(static_cast<intptr_t>(slot)); }
void on(lv_obj_t *object, std::initializer_list<lv_event_code_t> codes, lv_event_cb_t callback, int data = 0);
void take_gestures(lv_obj_t *object, lv_event_cb_t swiped); /* swipes on it, or on what it holds, end here */
/* The touch that is down now is spent: it must not press or hold what shows next. */
void wait_release_all();
bool touch_down();
lv_point_t touch_point();
extern lv_point_t touch_start; /* where the finger that is down came down */
/* The most fingers down during this touch, and now; without a source (the native tests) every swipe counts as one
 * finger. */
extern int (*finger_peak)(), (*finger_now)();
/* A finger on a fader or slider: its number changes at most this often, and the PC's reading does not pull the knob
 * back until HoldMs after the last touch. */
constexpr uint32_t ReadoutMs = 125, HoldMs = 1500;
inline bool several_fingers() { return finger_peak && finger_peak() >= 2; }
/* Inside a gesture event: the swipe's direction if it is one of `wanted` and ours to act on, else LV_DIR_NONE. The
 * touch is then spent, so there is no tap for what the swipe began on. */
lv_dir_t take_swipe(int wanted);
/* A short shake toward the swipe: there is nothing further that way. */
void shake(lv_obj_t *what, int step);
/* Nothing is marked for drawing until marks_on(). Sizes changed before this are laid out first: done in between, the
 * areas they mark would be lost, and the glass kept the old ones. */
void marks_off(lv_obj_t *obj);
void marks_on(lv_obj_t *obj);
} // namespace ui
