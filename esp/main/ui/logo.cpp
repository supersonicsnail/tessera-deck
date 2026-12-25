/* The Tessera mark on top of the rail. A long press on it opens the About sheet; while the panel is locked a lock badge
 * takes its place. */
#include "screens.h"
#include <cstdio>

namespace ui {
char firmware_version[32] = "unknown";
constexpr uint32_t LockHoldMs = 2000; /* holding the badge this long unlocks */

/* ---- The About sheet: the firmware, the PC link, Wi-Fi and a brightness slider ---- */
static lv_obj_t *about = nullptr;
static lv_subject_t *brightness_subject = nullptr; /* the slider and its percentage */
bool about_open() { return about; }
static void close_about() {
    if (about) lv_obj_delete(about);
    about = nullptr;
}
static void show_link(lv_obj_t *line, int32_t linked) {
    lv_label_set_text(line, linked == 1 ? "PC connected" : "PC not connected");
    set_text_color(line, linked == 1 ? Accent : Amber);
}
static void show_wifi(lv_timer_t *timer) {
    constexpr int Connected = 2, Failed = 3; /* wifi_service.h */
    auto *line = static_cast<lv_obj_t *>(lv_timer_get_user_data(timer));
    char text[96];
    const int state = link_wifi_line(text, sizeof(text));
    if (!strcmp(lv_label_get_text(line), text)) return; /* unchanged: no restyle, no redraw */
    lv_label_set_text(line, text);
    set_text_color(line, state == Connected ? Accent : state == Failed ? Amber : Soft);
}
static void brightness_moved(lv_event_t *event) {
    /* Every step lights the panel; the level is saved (and the host told) once, when the finger lifts. */
    deck_model_request_brightness(lv_slider_get_value(lv_event_get_target_obj(event)),
                                  lv_event_get_code(event) == LV_EVENT_RELEASED);
}
static void build_brightness(lv_obj_t *card, int card_w) {
    constexpr int Y = 245;
    /* The slider and the percentage share one subject: a drag updates the number with no code of ours. */
    lv_subject_set_int(brightness_subject, deck_model_brightness());
    label(card, "Brightness", 40, Y, card_w - 200, &fq_font_dejavu_24, Soft);
    lv_label_bind_text(right_aligned(label(card, "", card_w - 160, Y, 125, &fq_font_dejavu_24, Text)),
                       brightness_subject, "%d %%");
    auto *slider = lv_slider_create(card);
    lv_obj_set_pos(slider, 50, 318);
    lv_obj_set_size(slider, card_w - 100, 25);
    lv_slider_set_range(slider, 1, 100);
    lv_slider_bind_value(slider, brightness_subject);
    lv_obj_set_style_bg_color(slider, lv_color_hex(Line), LV_PART_MAIN);
    lv_obj_set_style_bg_color(slider, lv_color_hex(Accent), LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(slider, lv_color_hex(Text), LV_PART_KNOB);
    lv_obj_set_style_pad_all(slider, 13, LV_PART_KNOB);
    lv_obj_set_ext_click_area(slider, 25); /* a fingertip, not a thin bar */
    on(slider, {LV_EVENT_VALUE_CHANGED, LV_EVENT_RELEASED}, brightness_moved);
}
static void open_about(lv_event_t *) {
    if (about || deck_model_locked()) return;
    constexpr int CardW = 700, CardH = 413, Left = 40, LineW = CardW - 2 * Left;
    const lv_font_t *font = &fq_font_dejavu_24;
    about = lv_obj_create(screen);
    flat(about, Bg);
    lv_obj_set_style_bg_opa(about, LV_OPA_70, 0);
    lv_obj_set_pos(about, 0, 0);
    lv_obj_set_size(about, W, H);
    /* A tap outside the card closes it */
    on(about, {LV_EVENT_CLICKED}, [](lv_event_t *event) {
        if (lv_event_get_target(event) == about) close_about();
    });
    auto *card = box(about, Rail + (W - Rail - CardW) / 2, (H - CardH) / 2, CardW, CardH, 28, Card);
    lv_obj_set_clickable(card, true);
    border(card, 2, Line);
    label(card, "Tessera", Left, 30, LineW, &fq_font_dejavu_bold_34, Text);
    char version[48];
    snprintf(version, sizeof(version), "Firmware %s", firmware_version);
    label(card, version, Left, 88, LineW, font, Soft);
    lv_obj_bind_int(label(card, "", Left, 128, LineW, font, Accent), link_subject, show_link);
    auto *wifi = label(card, "", Left, 168, LineW, font, Soft); /* refreshed every second */
    auto *timer = lv_timer_create(show_wifi, 1000, wifi);
    show_wifi(timer);
    lv_obj_add_event_cb(
        wifi, [](lv_event_t *event) { lv_timer_delete(static_cast<lv_timer_t *>(lv_event_get_user_data(event))); },
        LV_EVENT_DELETE, timer);
    build_brightness(card, CardW);
}

/* ---- The mark, and the lock over it ---- */
static struct {
    lv_obj_t *badge, *ring;
    uint32_t pressed_at = 0;
} lock;
void update_lock() {
    const int locked = deck_model_locked() ? 1 : 0;
    if (locked) close_about();
    lv_subject_set_int(lock_subject, locked); /* the logo and the lock badge follow */
    const bool holding = locked && lv_obj_has_state(lock.badge, LV_STATE_PRESSED);
    const uint32_t held = holding ? LV_MIN(millis() - lock.pressed_at, LockHoldMs) : 0;
    lv_arc_set_value(lock.ring, static_cast<int32_t>(held * 100 / LockHoldMs));
    if (held < LockHoldMs) return;
    deck_model_set_locked(false);
    deck_model_queue_line("{\"type\":\"unlocked\"}");
    wait_release_all(); /* the same touch must not tap what shows next */
}
/* A 3 x 3 mosaic on the brand gradient; the top-right tile has broken loose. */
static void build_mark(lv_obj_t *parent, int x, int y) {
    constexpr int Tile = 16, Pitch = Tile + 4;
    for (int row = 0; row < 3; ++row)
        for (int col = 0; col < 3; ++col)
            if (row || col < 2)
                box(parent, x + col * Pitch, y + 5 + row * Pitch, Tile, Tile, 5, sweep((row + col) / 4.f));
    box(parent, x + 43, y, 15, 15, 5, Amber);
}
void build_logo(lv_obj_t *rail) {
    constexpr int Side = 68;
    brightness_subject = lv_subject_create(LV_SUBJECT_TYPE_INT);
    auto *logo = clear_box(rail, 0, 10, Rail, 85);
    lv_obj_set_clickable(logo, true);
    build_mark(logo, (Rail - 58) / 2, 15);
    on(logo, {LV_EVENT_LONG_PRESSED}, open_about);
    lock.badge = button(rail, 19, 18, Side, Side, Side / 2, RailOn, nullptr);
    on(lock.badge, {LV_EVENT_PRESSED}, [](lv_event_t *) { lock.pressed_at = millis(); });
    glyph(lock.badge, "lc:e10b", Side / 2, Side / 2, 33, Amber);
    lock.ring = make_ring(lock.badge, Side, 4, Amber, Accent, 0);
    lv_obj_bind_bool(logo, lock_subject, lv_obj_set_hidden);
    lv_obj_bind_int(lock.badge, lock_subject,
                    [](lv_obj_t *badge, int32_t locked) { lv_obj_set_hidden(badge, locked != 1); });
}
} // namespace ui
