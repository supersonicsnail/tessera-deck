/* Couch controls the foreground Windows app. A drag lasts for one stroke only. */
#include "screens.h"
#include <cstdlib>
#include <iterator>

namespace ui {
namespace {
constexpr int KeyboardY = 298, PadWidth = 968;
constexpr const char *Lower = "1234567890qwertyuiopasdfghjkl;zxcvbnm,./";
constexpr const char *Upper = "!@#$%^&*()QWERTYUIOPASDFGHJKL:ZXCVBNM<>?";
constexpr char Symbols[] = "1234567890-=_+[]{}|~!@#$%^&*()\\`'\":;?,./";
static_assert(sizeof(Symbols) == 41);
constexpr const char *Mods[] = {"", "ctrl", "alt", "shift"};
constexpr const char *Keys[] = {"esc", "alt+tab", "win", "win+d", "mediaprev", "playpause", "medianext",
                               "volumedown", "volumemute", "volumeup", "backspace", "tab", "enter", "delete",
                               "left", "up", "down", "right"};
struct {
    lv_obj_t *board, *toggle, *speed, *drag, *hint, *letters[40], *mod[4], *symbols;
    bool open, armed, symbols_on, tracking, moved, scrolling, dragging;
    int modifier, gain = 2;
    lv_point_t start, last;
    uint32_t began, sent;
} pad;

void refresh_keys() {
    const char *chars = pad.symbols_on ? Symbols : pad.modifier == 3 ? Upper : Lower;
    for (int i = 0; i < 40; ++i) {
        char letter[] = {chars[i], 0};
        set_text(pad.letters[i], letter);
    }
    for (int i = 1; i <= 3; ++i) set_bg(pad.mod[i], pad.modifier == i ? OkBg : RailOn);
    set_bg(pad.symbols, pad.symbols_on ? OkBg : RailOn);
}
void arm(bool on) {
    pad.armed = on;
    set_bg(pad.drag, on ? OkBg : RailOn);
    set_text(pad.hint, on ? "Slide to drag, lift to drop" : "Slide to move   /   Tap to click");
}
void slide(void *obj, int32_t y) { lv_obj_set_y(static_cast<lv_obj_t *>(obj), y); }
void keyboard(bool open) {
    pad.open = open;
    pad.modifier = 0;
    pad.symbols_on = false;
    refresh_keys();
    arm(false);
    set_text(pad.toggle, open ? "Hide keys" : "Keyboard");
    lv_anim_t anim;
    lv_anim_init(&anim);
    lv_anim_set_var(&anim, pad.board);
    lv_anim_set_exec_cb(&anim, slide);
    lv_anim_set_values(&anim, lv_obj_get_y(pad.board), open ? KeyboardY : H);
    lv_anim_set_duration(&anim, 170);
    lv_anim_set_path_cb(&anim, lv_anim_path_ease_out);
    lv_anim_start(&anim);
}
enum Control { Left = 100, Right, Drag, Speed, Toggle, SymbolsKey, Space, ModBase = 110, LetterBase = 120 };
void control(lv_event_t *event) {
    if (!can_send() || several_fingers()) return;
    int i = slot_of(event);
    if (i == Toggle) return keyboard(!pad.open);
    if (i == Drag) return arm(!pad.armed);
    if (i == Speed) {
        pad.gain = pad.gain % 3 + 1;
        set_text(pad.speed, pad.gain == 1 ? "Slow" : pad.gain == 2 ? "Normal" : "Fast");
        return;
    }
    if (i == SymbolsKey) {
        pad.symbols_on = !pad.symbols_on;
        pad.modifier = 0;
    } else if (i == Space || (i >= LetterBase && i - LetterBase < static_cast<int>(std::size(pad.letters)))) {
        int c = i == Space ? ' ' : lv_label_get_text(pad.letters[i - LetterBase])[0];
        const char *mod = pad.modifier < 3 && !pad.symbols_on ? Mods[pad.modifier] : "";
        send("{\"type\":\"couch\",\"do\":\"char\",\"v\":%d,\"mod\":\"%s\"}", c, mod);
        if (!pad.modifier) return;
        pad.modifier = 0;
    } else if (i > ModBase && i - ModBase < static_cast<int>(std::size(Mods))) {
        pad.modifier = pad.modifier == i - ModBase ? 0 : i - ModBase;
        pad.symbols_on = false;
    } else if (i == Left || i == Right) {
        send("{\"type\":\"couch\",\"do\":\"%s\"}", i == Left ? "left" : "right");
        return;
    } else if (i >= 0 && i < static_cast<int>(std::size(Keys))) {
        send("{\"type\":\"couch\",\"do\":\"key\",\"v\":\"%s\",\"mod\":\"%s\"}", Keys[i], Mods[pad.modifier]);
        if (!pad.modifier) return;
        pad.modifier = 0;
    } else {
        return;
    }
    refresh_keys();
}
void stop_stroke() {
    if (pad.dragging) send("{\"type\":\"couch\",\"do\":\"up\"}");
    pad.tracking = pad.dragging = false;
    if (pad.armed) arm(false);
}
void stroke(lv_event_t *event) {
    auto code = lv_event_get_code(event);
    lv_point_t p;
    lv_indev_get_point(lv_indev_active(), &p);
    if (!can_send() || several_fingers() || code == LV_EVENT_PRESS_LOST) return stop_stroke();
    if (code == LV_EVENT_PRESSED) {
        pad.start = pad.last = p;
        pad.began = millis();
        pad.tracking = true;
        pad.scrolling = slot_of(event);
        pad.moved = false;
        return;
    }
    if (!pad.tracking) return;
    if (code == LV_EVENT_RELEASED) {
        if (!pad.moved && !pad.scrolling && !pad.armed && millis() - pad.began < 350)
            send("{\"type\":\"couch\",\"do\":\"left\"}");
        return stop_stroke();
    }
    if (!pad.moved && abs(p.x - pad.start.x) + abs(p.y - pad.start.y) < 9) return;
    pad.moved = true;
    int dx = p.x - pad.last.x, dy = p.y - pad.last.y;
    if (pad.scrolling) {
        int steps = -dy / 32;
        if (steps) send("{\"type\":\"couch\",\"do\":\"scroll\",\"v\":%d}", steps);
        pad.last.y -= steps * 32;
        return;
    }
    if (!dx && !dy && (!pad.dragging || millis() - pad.sent < 200)) return;
    pad.dragging = pad.armed;
    pad.last = p;
    pad.sent = millis();
    send("{\"type\":\"couch\",\"do\":\"%s\",\"x\":%d,\"y\":%d}", pad.dragging ? "drag" : "move",
         dx * pad.gain, dy * pad.gain);
}
lv_obj_t *key(lv_obj_t *parent, int x, int y, int w, int h, const char *name, int id, bool accent = false) {
    auto *b = button(parent, x, y, w, h, 16, accent ? OkBg : RailOn, control, id);
    pressed_bg(b, Line);
    if (id == 7 || id == 9 || id == 10 || (id >= 13 && id <= 17))
        on(b, {LV_EVENT_LONG_PRESSED_REPEAT}, control, id);
    const auto *font = id >= LetterBase ? &fq_font_dejavu_bold_30 : &fq_font_dejavu_bold_20;
    return caption(b, name, w, font, Text);
}
void build_keyboard(lv_obj_t *area) {
    pad.board = box(area, 0, H, ContentW, H - KeyboardY, 0, Bg);
    lv_obj_set_clickable(pad.board, true);
    for (int i = 0; i < 40; ++i)
        pad.letters[i] = key(pad.board, i % 10 * 98, 12 + i / 10 * 96, 90, 86, "", LetterBase + i);
    const char *side[] = {"Backspace", "Tab", "Enter", "Delete"};
    for (int i = 0; i < 4; ++i) key(pad.board, 980, 12 + i * 96, 140, 86, side[i], 10 + i, i == 2);
    const char *names[] = {"Ctrl", "Alt", "Shift", "#+=", "Space", "Left", "Up", "Down", "Right"};
    int x = 0;
    for (int i = 0; i < 9; ++i) {
        int w = i == 4 ? 320 : 92;
        int id = i < 3 ? ModBase + i + 1 : i == 3 ? SymbolsKey : i == 4 ? Space : 14 + i - 5;
        auto *b = lv_obj_get_parent(key(pad.board, x, 396, w, 86, names[i], id));
        if (i < 3) pad.mod[i + 1] = b;
        if (i == 3) pad.symbols = b;
        x += w + 8;
    }
    refresh_keys();
}
} // namespace

void build_couch() {
    auto *area = clear_box(views[ViewCouch], Pad, 0, ContentW, H);
    label(area, "Couch", 0, 22, 200, &fq_font_dejavu_bold_34, Text);
    right_aligned(label(area, "Pointer speed", 520, 30, 216, &fq_font_dejavu_20, Muted));
    pad.speed = key(area, 754, 12, 150, 60, "Normal", Speed);
    pad.toggle = key(area, 916, 12, 204, 60, "Keyboard", Toggle, true);
    const char *names[] = {"Esc", "Alt+Tab", "Win", "Desktop", "Prev", "Play", "Next", "Vol -", "Mute", "Vol +"};
    int x = 0;
    for (int i = 0; i < 10; ++i) {
        int width = i == 1 || i == 3 ? 123 : 98;
        key(area, x, 88, width, 68, names[i], i);
        x += width + 10;
    }
    for (int i = 0; i < 2; ++i) {
        auto *zone = box(area, i ? PadWidth + 14 : 0, 172, i ? 138 : PadWidth, 500, 24, Card);
        border(zone, 2, Line);
        lv_obj_set_clickable(zone, true);
        lv_obj_set_press_lock(zone, true);
        on(zone, {LV_EVENT_PRESSED, LV_EVENT_PRESSING, LV_EVENT_RELEASED, LV_EVENT_PRESS_LOST}, stroke, i);
        if (i) {
            centered(label(zone, "Scroll", 0, 235, 138, &fq_font_dejavu_bold_20, Soft));
            for (int y : {48, 356}) box(zone, 66, y, 6, 96, 3, Line);
        } else {
            glyph(zone, "lc:e449", PadWidth / 2, 214, 60, Accent);
            pad.hint = centered(label(zone, "", 0, 265, PadWidth, &fq_font_dejavu_24, Soft));
        }
    }
    key(area, 0, 688, 440, 92, "Left click", Left);
    pad.drag = lv_obj_get_parent(key(area, 454, 688, 212, 92, "Drag", Drag));
    key(area, 680, 688, 440, 92, "Right click", Right);
    arm(false);
    build_keyboard(area);
    add_offline_card(area);
}
void update_couch() {
    if (view == ViewCouch && !drawer_open() && can_send() && !deck_model_dimmed()) return;
    if (pad.tracking || pad.armed) stop_stroke();
    if (pad.open) keyboard(false);
}
} // namespace ui
