/* The mixer: one fader a sound source of the PC, over the screen's whole height (no heading). */
#include "screens.h"
#include "icon_pack.h"
#include <cstdio>

namespace ui {
constexpr int FaderGap = 16, KnobH = 55, TrackH = H - 2 * Top - 270;
constexpr uint32_t SendMs = 120, MutedInk = 0xFF8A8A;
struct MixerStrip {
    deck_fader_t shown{};
    Fader fader;
    lv_obj_t *value = nullptr, *mute = nullptr, *icon = nullptr;
    uint32_t hold = 0, sent = 0, readout = 0;
};
static MixerStrip strips[DECK_FADERS_MAX];
static struct {
    lv_obj_t *area = nullptr;
    int count = 0;
    uint32_t version = 0; /* 0: look again at the next tick */
} mixer;

static void draw_strip(int i, bool dragging = false) {
    auto &strip = strips[i];
    const auto &shown = strip.shown;
    move_fader(strip.fader, shown.level, 100);
    /* Muted keeps its level, dimmed: a full grey bar read as 100 %. */
    set_bg(strip.fader.fill, shown.muted ? mix(Card, shown.color, .3f) : shown.color);
    /* Only the digits are rate limited: the knob, the fill and the sound keep up with the finger. */
    if (dragging && millis() - strip.readout < ReadoutMs) return;
    strip.readout = millis();
    char text[12];
    if (shown.muted)
        snprintf(text, sizeof(text), "Muted");
    else
        snprintf(text, sizeof(text), "%d %%", shown.level);
    set_text(strip.value, text);
    set_text_color(strip.value, shown.muted ? MutedInk : mix(shown.color, Text, .35f));
    set_bg(strip.mute, shown.muted ? 0x3A1D24 : Card);
    set_color(strip.mute, LV_STYLE_BORDER_COLOR, shown.muted ? Red : Line);
    set_text_color(strip.icon, shown.muted ? MutedInk : Muted);
    /* Muted: the crossed-out speaker or microphone. */
    char packed[5]{};
    if (deck_lucide_glyph(shown.mic ? (shown.muted ? "lc:e119" : "lc:e118") : (shown.muted ? "lc:e1ac" : "lc:e1ab"),
                          packed))
        set_text(strip.icon, packed);
}
/* The host's reading must not pull the knob back under the finger. */
static void hold(MixerStrip &strip) {
    strip.hold = millis() + HoldMs;
    mixer.version = 0;
}
static void fader_touch(lv_event_t *event) {
    const int i = slot_of(event);
    if (i >= mixer.count || !lv_indev_active() || deck_model_locked()) return;
    auto &strip = strips[i];
    const int level = fader_level(strip.fader, 100);
    const bool released = lv_event_get_code(event) == LV_EVENT_RELEASED;
    hold(strip);
    if (level == strip.shown.level && !released) {
        if (millis() - strip.readout >= ReadoutMs) draw_strip(i);
        return;
    }
    strip.shown.level = static_cast<uint8_t>(level);
    draw_strip(i, !released);
    if (!released && millis() - strip.sent < SendMs) return;
    strip.sent = millis();
    send("{\"type\":\"fader\",\"id\":\"%s\",\"level\":%d}", strip.shown.id, level);
}
static void mute_pressed(lv_event_t *event) {
    const int i = slot_of(event);
    if (i >= mixer.count || deck_model_locked()) return;
    auto &strip = strips[i];
    strip.shown.muted = !strip.shown.muted;
    hold(strip);
    draw_strip(i);
    send("{\"type\":\"mute\",\"id\":\"%s\"}", strip.shown.id);
}
static void build_strips() {
    lv_obj_clean(mixer.area);
    if (!mixer.count) empty_note(mixer.area, "The PC has not sent its sound yet", 300);
    /* As wide as seven need, at most a comfortable strip; fewer faders sit together in the middle. */
    const int in_row = LV_MAX(1, mixer.count), most = mixer.count < DECK_FADERS_MAX ? 250 : 220;
    const int width = LV_MIN(most, (ContentW - (in_row - 1) * FaderGap) / in_row), track_w = LV_MIN(138, width - 20);
    constexpr int NameY = 80 + TrackH + 25, MuteY = NameY + 45, MuteH = 85;
    const int mute_w = width - 2 * 18;
    for (int i = 0; i < mixer.count; ++i) {
        auto &strip = strips[i];
        strip.hold = 0;
        auto *card = box(mixer.area, 0, 0, width, H - 2 * Top, 25, Card); /* the area's flex row places it */
        /* A drag or touch on a fader column must never bubble up as a back-swipe on the mixer screen. */
        lv_obj_set_clickable(card, true);
        lv_obj_set_gesture_bubble(card, false);
        strip.value = centered(label(card, "", 0, 23, width, &fq_font_dejavu_bold_30, Text));
        strip.fader = make_fader(card, width, 80, track_w, TrackH, KnobH, strip.shown.color);
        lv_obj_set_gesture_bubble(strip.fader.zone, false);
        on(strip.fader.zone, {LV_EVENT_PRESSED, LV_EVENT_PRESSING, LV_EVENT_RELEASED}, fader_touch, i);
        centered(label(card, strip.shown.name, 5, NameY, width - 2 * 5, &fq_font_dejavu_24, Soft));
        /* Mute: a pill as wide as the strip allows, easier to hit than a disc. */
        strip.mute = button(card, 18, MuteY, mute_w, MuteH, MuteH / 2, Card, mute_pressed, i);
        lv_obj_set_gesture_bubble(strip.mute, false);
        lv_obj_set_style_border_width(strip.mute, 2, 0);
        strip.icon =
            glyph(strip.mute, strip.shown.mic ? "lc:e118" : "lc:e1ab", mute_w / 2 - 2, MuteH / 2 - 2, 40, Muted);
        draw_strip(i);
    }
}
static bool same_strips(const deck_fader_t *latest, int count) {
    if (count != mixer.count || !lv_obj_get_child_count(mixer.area)) return false;
    for (int i = 0; i < count; ++i) {
        const auto &shown = strips[i].shown;
        if (strcmp(latest[i].id, shown.id) || strcmp(latest[i].name, shown.name) || latest[i].mic != shown.mic)
            return false;
    }
    return true;
}
/* Marked as two areas each, not part by part: seven faders moving at once came to more areas than LVGL keeps, and it
 * then drew the entire screen. */
static void change_strip(int i, const deck_fader_t &latest) {
    auto &strip = strips[i];
    const bool look = latest.muted != strip.shown.muted || latest.color != strip.shown.color;
    if (latest.level == strip.shown.level && !look) return;
    strip.shown = latest;
    marks_off(mixer.area);
    draw_strip(i);
    lv_obj_update_layout(mixer.area);
    marks_on(mixer.area);
    if (look)
        lv_obj_invalidate(lv_obj_get_parent(strip.fader.zone));
    else {
        lv_obj_invalidate(strip.fader.zone);
        lv_obj_invalidate(strip.value);
    }
}
void sync_faders() {
    deck_fader_t latest[DECK_FADERS_MAX]{};
    const uint32_t version = deck_model_faders_version();
    const int count = deck_model_faders(latest, DECK_FADERS_MAX);
    bool held = false;
    if (same_strips(latest, count)) {
        for (int i = 0; i < count; ++i) {
            auto &until = strips[i].hold;
            if (until && !due(until)) {
                held = true;
                continue;
            }
            until = 0;
            change_strip(i, latest[i]);
        }
    } else {
        for (int i = 0; i < DECK_FADERS_MAX; ++i) strips[i].shown = latest[i];
        mixer.count = count;
        marks_off(mixer.area);
        build_strips();
        lv_obj_update_layout(mixer.area);
        marks_on(mixer.area);
        draw_in_strips(mixer.area);
    }
    mixer.version = held ? 0 : version; /* until the finger is gone */
}
void update_mixer() {
    if (mixer.version != deck_model_faders_version()) sync_faders();
}
void build_mixer() {
    auto *root = views[ViewMixer];
    take_gestures(root, back_to_keys);
    auto *area = mixer.area = cards[ViewMixer] = clear_box(root, Pad, Top, ContentW, H - 2 * Top);
    lv_obj_set_clickable(area, true);
    lv_obj_set_flex_flow(area, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(area, FaderGap, 0);
    lv_obj_set_flex_align(area, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    add_offline_card(area);
    bsp_display_cull_children(area);
}
} // namespace ui
