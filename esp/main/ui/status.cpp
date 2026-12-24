/* The PC's readings (CPU, memory, network...): a card each, with the last few minutes as bars. */
#include "screens.h"
#include <cstdio>

namespace ui {
constexpr int Gap = 16, Inset = 23, CardW = (ContentW - 3 * Gap) / 4,
              CardH = (BodyH - 2 * Gap) / 3; /* three rows of four fill the screen */
constexpr int Inner = CardW - 2 * Inset, ValueY = 55, ValueH = 78, ValueGap = 8;
/* The panel samples the level itself every SampleMs, so the history moves at an even pace whatever the host sends; a
 * card that changes reading starts again. */
constexpr int Samples = 36;
constexpr uint32_t SampleMs = 3000;
struct StatHistory {
    char name[sizeof(deck_stat_t::name)];
    uint8_t level[Samples];
    int count;
    uint32_t color;
    bool known;
};
struct StatCard {
    lv_obj_t *card = nullptr, *name = nullptr, *value = nullptr, *unit = nullptr, *spark = nullptr;
    StatHistory history{};
    uint8_t now = 0;
};
static StatCard stats[DECK_STATS_MAX];
static struct {
    lv_obj_t *area, *summary;
    int count = -1;
    uint32_t version = 0, sampled = 0;
} status;

/* Bars, newest on the right, older ones fainter. */
static void spark_draw(lv_event_t *event) {
    const auto &history = stats[slot_of(event)].history;
    lv_layer_t *layer = lv_event_get_layer(event);
    lv_area_t area;
    lv_obj_get_coords(lv_event_get_current_target_obj(event), &area);
    constexpr int BarGap = 3;
    const int w = lv_area_get_width(&area), h = lv_area_get_height(&area), bar = (w - (Samples - 1) * BarGap) / Samples;
    const int left = area.x1 + (w - (Samples * bar + (Samples - 1) * BarGap)); /* flush right, as the newest bar is */
    lv_draw_rect_dsc_t dsc;
    lv_draw_rect_dsc_init(&dsc);
    dsc.bg_color = lv_color_hex(0x152024);
    const lv_area_t floor = {area.x1, area.y2 - 1, area.x2, area.y2};
    lv_draw_rect(layer, &dsc, &floor);
    dsc.radius = bar / 2;
    for (int age = LV_MIN(history.count, Samples) - 1; age >= 0;
         --age) { /* 0: newest; the history fills in from the right */
        const int k = Samples - 1 - age, level = history.level[(history.count - 1 - age) % Samples],
                  top = h - LV_MAX(bar, h * level / 100);
        dsc.bg_color = lv_color_hex(mix(Bg, history.color, .35f + .65f * (Samples - age) / Samples));
        const lv_area_t at = {left + k * (bar + BarGap), area.y1 + top, left + k * (bar + BarGap) + bar - 1, area.y2};
        lv_draw_rect(layer, &dsc, &at);
    }
}
static void sample_stats() {
    if (millis() - status.sampled < SampleMs) return;
    status.sampled = millis();
    for (int i = 0; i < status.count; ++i) {
        auto &history = stats[i].history;
        if (!history.known) continue;
        history.level[history.count % Samples] = stats[i].now;
        ++history.count;
        if (history.count >= 2 * Samples) history.count -= Samples; /* keep the ring index small, the order the same */
        if (view == ViewStatus) lv_obj_invalidate(stats[i].spark);
    }
}
/* "123.4M /s" or "12d 23h" is wider than the card in the big font: step down until value, gap and unit fit. Measured as
 * text, not as label widths: a label's width is only right after a layout pass. */
static void fit_value(const StatCard &shown, const deck_stat_t &stat) {
    const int unit_w = text_size(stat.unit, &fq_font_dejavu_24).x;
    for (const lv_font_t *font : {&fq_font_montserrat_60, &lv_font_montserrat_40, &lv_font_montserrat_32}) {
        lv_obj_set_style_text_font(shown.value, font, 0);
        if (text_size(stat.value, font).x + ValueGap + unit_w <= Inner)
            break; /* the flex row keeps the gap even for no unit */
    }
}
static void draw_stat(StatCard &shown, const deck_stat_t &stat) {
    auto &history = shown.history;
    set_text(shown.name, stat.name);
    if (strcmp(history.name, stat.name)) {
        memcpy(history.name, stat.name, sizeof(history.name));
        history.count = 0;
        lv_obj_invalidate(shown.spark);
    }
    history.known = strcmp(stat.value, "--") != 0;
    history.color = stat.color;
    shown.now = static_cast<uint8_t>(LV_CLAMP(0, stat.percent, 100));
    if (strcmp(lv_label_get_text(shown.value), stat.value) || strcmp(lv_label_get_text(shown.unit), stat.unit)) {
        set_text(shown.value, stat.value);
        set_text(shown.unit, stat.unit);
        fit_value(shown, stat);
    }
    set_text_color(shown.value, stat.color);
    set_text_color(shown.unit, mix(stat.color, Soft, .5f));
    /* A bar at once */
    if (!history.count && history.known) {
        history.level[0] = shown.now;
        history.count = 1;
        lv_obj_invalidate(shown.spark);
    }
    set_bg(shown.card, stat.warn ? WarnBg : Card);
}
static lv_obj_t *row_label(lv_obj_t *row, const lv_font_t *font) {
    auto *shown = lv_label_create(row);
    lv_label_set_text(shown, "");
    lv_obj_set_style_text_font(shown, font, 0);
    return shown;
}
static void build_card(int i) {
    constexpr int SparkY = ValueY + ValueH + 20; /* from under the value to the card's foot */
    auto &stat = stats[i];
    auto *card = stat.card = box(status.area, 0, 0, CardW, CardH, 25, Card);
    stat.name = label(card, "", Inset, 23, Inner, &fq_font_dejavu_24, Muted);
    auto *row = clear_box(card, Inset, ValueY, Inner, ValueH);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(row, ValueGap, 0);
    stat.value = row_label(row, &fq_font_montserrat_60);
    stat.unit = row_label(row, &fq_font_dejavu_24);
    lv_obj_set_style_pad_bottom(stat.unit, 11, 0);
    stat.spark = clear_box(card, Inset, SparkY, Inner, CardH - SparkY - 23);
    on(stat.spark, {LV_EVENT_DRAW_MAIN}, spark_draw, i);
}
void sync_stats() {
    deck_stat_t latest[DECK_STATS_MAX]{};
    const int count = deck_model_stats(latest, DECK_STATS_MAX);
    if (count != status.count) {
        lv_obj_clean(status.area);
        status.count = count;
        for (int i = 0; i < count; ++i) build_card(i);
        if (!count) empty_note(status.area, "The PC has not sent its readings yet", 150);
    }
    const char *warned = nullptr;
    for (int i = 0; i < count; ++i) {
        draw_stat(stats[i], latest[i]);
        if (latest[i].warn && !warned) warned = latest[i].name;
    }
    for (int i = count; i < DECK_STATS_MAX; ++i) stats[i].history = StatHistory{};
    char summary[40];
    if (warned)
        snprintf(summary, sizeof(summary), "%.15s is high", warned);
    else
        snprintf(summary, sizeof(summary), "%s", count ? "All good" : "");
    set_text(status.summary, summary);
    set_text_color(status.summary, warned ? Amber : Muted);
    status.version = deck_model_stats_version();
}
void update_status() {
    if (status.version != deck_model_stats_version()) sync_stats();
    sample_stats();
}
void build_status() {
    auto *root = views[ViewStatus];
    take_gestures(root, back_to_keys);
    head(root, "This PC", &status.summary);
    auto *area = status.area = cards[ViewStatus] = clear_box(root, Pad, BodyY, ContentW, H - BodyY);
    lv_obj_set_clickable(area, true);
    lv_obj_set_flex_flow(area, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_style_pad_column(area, Gap, 0);
    lv_obj_set_style_pad_row(area, Gap, 0);
    add_offline_card(area, status.summary);
    bsp_display_cull_children(area);
}
} // namespace ui
