#include "widgets.h"
#include "a8_font.h"
#include "deck_model.h"
#include "icon_pack.h"
#include "ui.h"
#include <cstdarg>
#include <cstdio>

namespace ui {
uint32_t mix(uint32_t from, uint32_t to, float t) {
    auto channel = [&](int shift) {
        const int a = (from >> shift) & 0xFF, b = (to >> shift) & 0xFF;
        return static_cast<uint32_t>(a + (b - a) * t + .5f) & 0xFF;
    };
    return channel(16) << 16 | channel(8) << 8 | channel(0);
}
uint32_t sweep(float t) { return t < .5f ? mix(Accent, Cyan, t * 2) : mix(Cyan, Purple, (t - .5f) * 2); }

bool host_linked() { return deck_model_host_linked(HostTimeoutMs); }
bool can_send() { return !deck_model_locked() && host_linked(); }
void send(const char *format, ...) {
    char line[128];
    va_list args;
    va_start(args, format);
    vsnprintf(line, sizeof(line), format, args);
    va_end(args);
    deck_model_queue_line(line);
}
/* ASCII only: UTF-8 multi-byte sequences are copied untouched. */
void title_case(const char *in, char *out, size_t size) {
    bool word_start = true;
    size_t n = 0;
    for (; *in && n + 1 < size; ++in, ++n) {
        const char c = *in;
        out[n] = word_start && c >= 'a' && c <= 'z' ? static_cast<char>(c - 32) : c;
        word_start = c == ' ' || c == '-' || c == '_' || c == '/';
    }
    out[n] = '\0';
}

/* Shared styles: LVGL keeps one copy for all objects instead of the same local properties on each one.
 * An added style still wins over the theme; a local property (a key's own color) wins over both. */
lv_style_t flat_style, key_down_style;
void init_styles() {
    lv_style_init(&flat_style);
    lv_style_set_bg_opa(&flat_style, LV_OPA_COVER);
    lv_style_set_border_width(&flat_style, 0);
    lv_style_set_pad_all(&flat_style, 0);
    lv_style_set_shadow_width(&flat_style, 0);
    /* A key under the finger: it darkens and sinks. */
    lv_style_init(&key_down_style);
    lv_style_set_bg_color(&key_down_style, lv_color_hex(PressedBg));
    lv_style_set_transform_width(&key_down_style, -5);
    lv_style_set_transform_height(&key_down_style, -5);
}
void flat(lv_obj_t *object, uint32_t color) {
    lv_obj_add_style(object, &flat_style, 0);
    lv_obj_set_style_bg_color(object, lv_color_hex(color), 0);
    lv_obj_set_scrollable(object, false);
}
/* Maps U+2713 ('✓', absent from DejaVu Sans subset) to U+F00C (LV_SYMBOL_OK, present in every fq_dejavu text font). */
const char *map_check_glyph(const char *s, char *buf, size_t size) {
    if (!s) return "";
    if (!strstr(s, "\xE2\x9C\x93")) return s;
    size_t o = 0;
    for (size_t i = 0; s[i] && o + 4 < size;) {
        if (static_cast<unsigned char>(s[i]) == 0xE2 && static_cast<unsigned char>(s[i + 1]) == 0x9C &&
            static_cast<unsigned char>(s[i + 2]) == 0x93) {
            buf[o++] = '\xEF';
            buf[o++] = '\x80';
            buf[o++] = '\x8C';
            i += 3;
        } else
            buf[o++] = s[i++];
    }
    buf[o] = '\0';
    return buf;
}
lv_obj_t *label(lv_obj_t *parent, const char *value, int x, int y, int width, const lv_font_t *font, uint32_t color) {
    char mapped[256];
    auto *result = lv_label_create(parent);
    lv_obj_set_pos(result, x, y);
    lv_obj_set_width(result, width);
    lv_label_set_text(result, map_check_glyph(value, mapped, sizeof(mapped)));
    lv_label_set_long_mode(result, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_font(result, font, 0);
    lv_obj_set_style_text_color(result, lv_color_hex(color), 0);
    lv_obj_set_height(result, lv_font_get_line_height(font));
    return result;
}
lv_obj_t *centered(lv_obj_t *label) {
    lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
    return label;
}
lv_obj_t *right_aligned(lv_obj_t *label) {
    lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_RIGHT, 0);
    return label;
}
lv_obj_t *caption(lv_obj_t *button, const char *text, int width, const lv_font_t *font, uint32_t color) {
    auto *words = centered(label(button, text, 0, 0, width, font, color));
    lv_obj_center(words);
    return words;
}
lv_obj_t *empty_note(lv_obj_t *area, const char *text, int y) {
    auto *note = centered(label(area, text, 0, y, ContentW, &fq_font_dejavu_24, Dim));
    lv_obj_set_ignore_layout(note, true);
    return note;
}
lv_obj_t *box(lv_obj_t *parent, int x, int y, int w, int h, int radius, uint32_t color) {
    auto *item = lv_obj_create(parent);
    flat(item, color);
    lv_obj_set_pos(item, x, y);
    lv_obj_set_size(item, w, h);
    lv_obj_set_style_radius(item, radius, 0);
    lv_obj_set_clickable(item, false);
    return item;
}
lv_obj_t *clear_box(lv_obj_t *parent, int x, int y, int w, int h) {
    auto *item = box(parent, x, y, w, h, 0, Bg);
    lv_obj_set_style_bg_opa(item, LV_OPA_TRANSP, 0);
    return item;
}
lv_obj_t *button(lv_obj_t *parent, int x, int y, int w, int h, int radius, uint32_t color, lv_event_cb_t clicked,
                 int data) {
    auto *item = lv_button_create(parent);
    flat(item, color);
    lv_obj_set_pos(item, x, y);
    lv_obj_set_size(item, w, h);
    lv_obj_set_style_radius(item, radius, 0);
    if (clicked) on(item, {LV_EVENT_CLICKED}, clicked, data);
    return item;
}
void border(lv_obj_t *object, int width, uint32_t color) {
    lv_obj_set_style_border_width(object, width, 0);
    lv_obj_set_style_border_color(object, lv_color_hex(color), 0);
}
lv_obj_t *pill(lv_obj_t *parent, int x, int y, int w, int h, const char *icon, const char *text, lv_event_cb_t clicked,
               int data) {
    auto *item = button(parent, x, y, w, h, h / 2, RailOn, clicked, data);
    pressed_bg(item, Line);
    lv_obj_set_ext_click_area(item, 20); /* about 80 px for a finger */
    if (icon)
        glyph(item, icon, w / 2, h / 2, 33, Soft);
    else
        caption(item, text, LV_SIZE_CONTENT, &fq_font_dejavu_24, Soft);
    return item;
}
/* An arrow with nothing further that way fades into the row colour (not LVGL's disabled state: the theme greys it
 * lighter). A tap on it still shakes the list. */
void arrow_look(lv_obj_t *pill, bool live) {
    set_bg(pill, live ? RailOn : Card);
    set_text_color(lv_obj_get_child(pill, 0), live ? Soft : Line);
}
lv_obj_t *back_button(lv_obj_t *parent, lv_event_cb_t clicked) {
    auto *item = button(parent, Pad, HeadButtonY, BackW, HeadButtonH, HeadButtonH / 2, RailOn, clicked);
    pressed_bg(item, Line);
    lv_obj_set_ext_click_area(item, 10);
    auto *arrow = lv_label_create(item);
    lv_label_set_text(arrow, LV_SYMBOL_LEFT);
    lv_obj_center(arrow);
    lv_obj_set_style_text_font(arrow, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(arrow, lv_color_hex(Text), 0);
    return item;
}
/* Decoded and scaled once into an A8 bitmap cache, avoiding LVGL's per-frame ARGB8888 transform layer. */
const lv_font_t *lucide(int px) { return a8_font_scaled(&deck_lucide_60, 60, px); }
lv_obj_t *glyph(lv_obj_t *parent, const char *name, int cx, int cy, int px, uint32_t color) {
    char packed[5]{};
    if (!deck_lucide_glyph(name, packed)) return nullptr;
    const lv_font_t *font = lucide(px);
    const int line = lv_font_get_line_height(font), w = px + 4;
    auto *item = label(parent, packed, cx - w / 2, cy - line / 2, w, font, color);
    lv_obj_set_style_text_align(item, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_clickable(item, false);
    return item;
}
/* A full circle that fills clockwise from the top for 0..100, with no knob and no touch of its own. */
lv_obj_t *make_ring(lv_obj_t *parent, int size, int width, uint32_t track, uint32_t fill, int value) {
    auto *arc = lv_arc_create(parent);
    lv_obj_set_size(arc, size, size);
    lv_arc_set_rotation(arc, 270);
    lv_arc_set_bg_angles(arc, 0, 360);
    lv_arc_set_range(arc, 0, 100);
    lv_arc_set_value(arc, value);
    lv_obj_remove_style(arc, nullptr, LV_PART_KNOB);
    lv_obj_set_clickable(arc, false);
    lv_obj_set_style_arc_width(arc, width, LV_PART_MAIN);
    lv_obj_set_style_arc_width(arc, width, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(arc, lv_color_hex(track), LV_PART_MAIN);
    lv_obj_set_style_arc_color(arc, lv_color_hex(fill), LV_PART_INDICATOR);
    return arc;
}
void head(lv_obj_t *parent, const char *title, lv_obj_t **summary) {
    auto *name = label(parent, title, Pad, 15, ContentW / 2, &fq_font_dejavu_bold_34, Text);
    *summary = right_aligned(label(parent, "", Pad + ContentW / 2, 0, ContentW / 2, &fq_font_dejavu_24, Muted));
    align_baseline(*summary, name);
}
int head_text_y(const lv_font_t *font) { return HeadButtonY + HeadButtonH / 2 - lv_font_get_line_height(font) / 2; }
void set_text(lv_obj_t *shown, const char *text) {
    if (shown && strcmp(lv_label_get_text(shown), text)) lv_label_set_text(shown, text);
}
void set_color(lv_obj_t *object, lv_style_prop_t prop, uint32_t hex, lv_style_selector_t selector) {
    const lv_color_t color = lv_color_hex(hex);
    lv_style_value_t value{};
    if (lv_obj_get_local_style_prop(object, prop, &value, selector) == LV_STYLE_RES_FOUND &&
        lv_color_eq(value.color, color))
        return;
    value.color = color;
    lv_obj_set_local_style_prop(object, prop, value, selector);
}
int ascent(lv_obj_t *shown) {
    const auto *font = lv_obj_get_style_text_font(shown, LV_PART_MAIN);
    return lv_font_get_line_height(font) - font->base_line;
}
void align_baseline(lv_obj_t *shown, lv_obj_t *to) {
    lv_obj_set_y(shown, lv_obj_get_style_y(to, LV_PART_MAIN) + ascent(to) - ascent(shown));
}
lv_point_t text_size(const char *text, const lv_font_t *font) {
    lv_point_t size;
    lv_text_get_size(&size, text, font, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    return size;
}
int wrap_label(lv_obj_t *shown, int lines) {
    lv_label_set_long_mode(shown, LV_LABEL_LONG_WRAP);
    lv_obj_set_height(shown, LV_SIZE_CONTENT);
    lv_obj_update_layout(shown);
    const int most = lines * lv_font_get_line_height(lv_obj_get_style_text_font(shown, LV_PART_MAIN));
    if (lv_obj_get_height(shown) > most) {
        lv_label_set_long_mode(shown, LV_LABEL_LONG_DOT);
        lv_obj_set_height(shown, most);
    }
    return LV_MIN(lv_obj_get_height(shown), most);
}

Fader make_fader(lv_obj_t *card, int card_w, int y, int zone_w, int height, int knob_h, uint32_t color) {
    constexpr int BarW = 28;
    const int knob_w = LV_MIN(95, zone_w - 10);
    Fader fader;
    fader.height = height;
    fader.knob_h = knob_h;
    fader.zone = clear_box(card, (card_w - zone_w) / 2, y, zone_w, height);
    lv_obj_set_clickable(fader.zone, true);
    box(fader.zone, (zone_w - BarW) / 2, 0, BarW, height, BarW / 2, Bg);
    fader.fill = box(fader.zone, (zone_w - BarW) / 2, 0, BarW, height, BarW / 2, color);
    fader.knob = box(fader.zone, (zone_w - knob_w) / 2, 0, knob_w, knob_h, 15, Text);
    return fader;
}
void move_fader(const Fader &fader, int level, int most) {
    const int fill = fader.height * level / most;
    lv_obj_set_y(fader.fill, fader.height - fill);
    lv_obj_set_height(fader.fill, fill);
    lv_obj_set_hidden(fader.fill, fill < 4);
    lv_obj_set_y(fader.knob, LV_CLAMP(0, fader.height - fill - fader.knob_h / 2, fader.height - fader.knob_h));
}
int fader_level(const Fader &fader, int most) {
    lv_area_t area;
    lv_obj_get_coords(fader.zone, &area);
    return LV_CLAMP(0, (area.y2 - touch_point().y) * most / LV_MAX(1, area.y2 - area.y1), most);
}

void on(lv_obj_t *object, std::initializer_list<lv_event_code_t> codes, lv_event_cb_t callback, int data) {
    for (auto code : codes) lv_obj_add_event_cb(object, callback, code, slot_data(data));
}
void take_gestures(lv_obj_t *object, lv_event_cb_t swiped) {
    lv_obj_set_clickable(object, true);
    lv_obj_set_gesture_bubble(object, false);
    on(object, {LV_EVENT_GESTURE}, swiped);
}
void wait_release_all() {
    for (auto *indev = lv_indev_get_next(nullptr); indev; indev = lv_indev_get_next(indev))
        lv_indev_wait_release(indev);
}
bool touch_down() {
    for (auto *indev = lv_indev_get_next(nullptr); indev; indev = lv_indev_get_next(indev))
        if (lv_indev_get_type(indev) == LV_INDEV_TYPE_POINTER && lv_indev_get_state(indev) == LV_INDEV_STATE_PRESSED)
            return true;
    return false;
}
lv_point_t touch_point() {
    lv_point_t point{};
    if (lv_indev_t *indev = lv_indev_active()) lv_indev_get_point(indev, &point);
    return point;
}
lv_point_t touch_start{};
int (*finger_peak)() = nullptr, (*finger_now)() = nullptr;
lv_dir_t take_swipe(int wanted) {
    auto *indev = lv_indev_active();
    if (!indev) return LV_DIR_NONE;
    const lv_dir_t dir = lv_indev_get_gesture_dir(indev);
    if (!(dir & wanted) || (dir == LV_DIR_RIGHT && several_fingers())) return LV_DIR_NONE;
    lv_indev_wait_release(indev);
    return deck_model_locked() ? LV_DIR_NONE : dir;
}
void shake(lv_obj_t *what, int step) {
    if (!what || lv_obj_is_hidden(what)) return;
    lv_anim_t shake;
    lv_anim_init(&shake);
    lv_anim_set_var(&shake, what);
    lv_anim_set_values(&shake, 0, 180);
    lv_anim_set_duration(&shake, 220);
    lv_anim_set_user_data(&shake, reinterpret_cast<void *>(static_cast<intptr_t>(step)));
    lv_anim_set_custom_exec_cb(&shake, [](lv_anim_t *anim, int32_t v) {
        const int step = static_cast<int>(reinterpret_cast<intptr_t>(lv_anim_get_user_data(anim)));
        lv_obj_set_style_translate_x(static_cast<lv_obj_t *>(anim->var),
                                     -step * 13 * lv_trigo_sin(static_cast<int16_t>(v)) / LV_TRIGO_SIN_MAX, 0);
    });
    lv_anim_start(&shake);
}
void marks_off(lv_obj_t *obj) {
    lv_obj_update_layout(obj);
    lv_display_enable_invalidation(lv_obj_get_display(obj), false);
}
void marks_on(lv_obj_t *obj) { lv_display_enable_invalidation(lv_obj_get_display(obj), true); }
} // namespace ui
