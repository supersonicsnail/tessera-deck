/* The ambient clock: a big clock built from brand-gradient tiles, the date, and the host's line with the weather. */
#include "screens.h"
#include "icon_pack.h"
#include "time_service.h"
#include <cctype>
#include <cstdio>

namespace ui {
lv_obj_t *ambient = nullptr;
const char *weather_shown = "";
static struct {
    lv_obj_t *tiles, *meridiem, *date, *line, *icon;
    int y = 0;
    char time[12] = "";
    uint32_t line_version = 0;
} clock_face;

/* The host sends words ("12 C, Light rain - Oslo"), not a code: the first word that matches picks the icon.
 * Precipitation goes before cloud, so "Rain showers" is rain and "Snow showers" is snow; the host adds "night"
 * after sunset at the place, so a clear night shows the moon. */
static void show_weather_icon(const char *line) {
    static const struct {
        const char *word, *icon;
        uint32_t color;
    } Icons[] = {{"thunder", "lc:e08c", Purple}, {"hail", "lc:e08b", Text},     {"snow", "lc:e090", Text},
                 {"drizzle", "lc:e08a", Cyan},   {"rain", "lc:e08e", Cyan},     {"shower", "lc:e08e", Cyan},
                 {"fog", "lc:e214", Soft},       {"overcast", "lc:e088", Soft}, {"cloudy night", "lc:e215", Text},
                 {"night", "lc:e11e", Text},     {"cloud", "lc:e216", Amber},   {"clear", "lc:e178", Amber}};
    char lower[DECK_AMBIENT_MAX + 1];
    size_t n = 0;
    for (; n < DECK_AMBIENT_MAX && line[n]; ++n)
        lower[n] = static_cast<char>(tolower(static_cast<unsigned char>(line[n])));
    lower[n] = '\0';
    if (char *city = strstr(lower, " - ")) *city = '\0'; /* the place is not the weather */
    char packed[5]{};
    weather_shown = "";
    for (const auto &item : Icons)
        if (strstr(lower, item.word) && deck_lucide_glyph(item.icon, packed)) {
            set_text_color(clock_face.icon, item.color);
            weather_shown = item.icon;
            break;
        }
    lv_label_set_text(clock_face.icon, packed);
    lv_obj_set_hidden(clock_face.icon, !packed[0]);
}

/* ---- The digits ---- */
/* A tile's colour: the same hue as the gradient's, pushed away from grey so it reads deeper without going dark. */
static uint32_t vivid(uint32_t c) {
    const float r = (c >> 16) & 0xFF, g = (c >> 8) & 0xFF, b = c & 0xFF, grey = .3f * r + .59f * g + .11f * b;
    auto push = [&](float v) {
        v = grey + (v - grey) * 1.6f;
        return static_cast<uint32_t>(v < 0 ? 0 : v > 255 ? 255 : v + .5f);
    };
    return push(r) << 16 | push(g) << 8 | push(b);
}
constexpr int Colon = 10;
static const char *const Digits[11][7] = {{"01110", "10001", "10011", "10101", "11001", "10001", "01110"},
                                          {"00100", "01100", "00100", "00100", "00100", "00100", "01110"},
                                          {"01110", "10001", "00001", "00010", "00100", "01000", "11111"},
                                          {"11110", "00001", "00001", "01110", "00001", "00001", "11110"},
                                          {"00010", "00110", "01010", "10010", "11111", "00010", "00010"},
                                          {"11111", "10000", "11110", "00001", "00001", "10001", "01110"},
                                          {"00110", "01000", "10000", "11110", "10001", "10001", "01110"},
                                          {"11111", "00001", "00010", "00100", "01000", "01000", "01000"},
                                          {"01110", "10001", "10001", "01110", "10001", "10001", "01110"},
                                          {"01110", "10001", "10001", "01111", "00001", "00010", "01100"},
                                          {"0", "0", "1", "0", "1", "0", "0"}};
static void draw_big_clock(const char *text, const char *meridiem) {
    const bool twelve = meridiem[0] != '\0';
    const int dot = twelve ? 34 : 38, pitch = twelve ? 39 : 44,
              space = twelve ? 26 : 30; /* with AM or PM a little smaller; about 1030 px wide */
    constexpr int Gap = 25;             /* digits to AM/PM */
    auto *suffix = clock_face.meridiem;
    lv_obj_clean(clock_face.tiles);
    lv_label_set_text(suffix, meridiem);
    lv_obj_update_layout(suffix);
    const int suffix_w = twelve ? Gap + lv_obj_get_width(suffix) : 0,
              glyphs = LV_MAX(1, static_cast<int>(strlen(text)));
    /* Two passes: measure the tiles that are lit (a "1" leaves its outer columns empty), then draw them centred. */
    int left = W, right = 0;
    auto tiles = [&](int x, bool draw) {
        for (int index = 0; text[index]; ++index) {
            const char c = text[index];
            const int digit = c == ':' ? Colon : c >= '0' && c <= '9' ? c - '0' : -1, columns = c == ':' ? 1 : 5;
            if (digit >= 0)
                for (int row = 0; row < 7; ++row)
                    for (int col = 0; col < columns; ++col) {
                        if (Digits[digit][row][col] != '1') continue;
                        const int at = x + col * pitch;
                        if (draw)
                            box(clock_face.tiles, at, row * pitch, dot, dot, 9,
                                vivid(sweep((index + col / 5.f) / glyphs)));
                        else {
                            left = LV_MIN(left, at);
                            right = LV_MAX(right, at + dot);
                        }
                    }
            x += columns * pitch - (pitch - dot) + space;
        }
    };
    tiles(0, false);
    /* The clock stays on for hours: it drifts a few pixels each minute so no tile burns in at one place. */
    const size_t length = strlen(text);
    const int minute = length && isdigit(static_cast<unsigned char>(text[length - 1])) ? text[length - 1] - '0' : 0;
    const int drift_x = (minute % 5) * 3 - 6, y = clock_face.y + ((minute / 5) % 2) * 4 - 2;
    lv_obj_set_y(clock_face.tiles, y);
    const int shift = (W - (right - left) - suffix_w) / 2 - left + drift_x;
    tiles(shift, true);
    lv_obj_set_pos(suffix, right + shift + Gap,
                   y + 7 * pitch - (pitch - dot) - ascent(suffix) - 11); /* on the digits' baseline */
}

/* ---- Showing and following ---- */
static void show_ambient(bool on) {
    if (on == (deck_model_screen() == DECK_SCREEN_AMBIENT)) return;
    confirm_stop();
    wait_release_all(); /* a touch that is down now, on the clock or on a key, presses nothing on the next screen */
    deck_model_set_screen(on ? DECK_SCREEN_AMBIENT : DECK_SCREEN_DECK);
    if (on) {
        clock_face.time[0] = '\0';
        clock_face.line_version = 0;
    }
    if (booting()) return; /* the boot screen loads the one asked for when it ends */
    /* Back on the deck, its screen comes from its picture as when the rail opens it. */
    const bool fresh = keys_picture_fresh();
    pictures_hold();
    lv_screen_load(on ? ambient : screen);
    if (on) return;
    keep_keys_picture(fresh);
    update_tile_cuts();
    pictures_open();
    if (!drawer_open()) show_keys_picture();
}
static void fill_ambient() {
    const char *now = time_service_time_text(), *meridiem = time_service_meridiem();
    char shown[sizeof(clock_face.time)];
    snprintf(shown, sizeof(shown), "%s%s", now, meridiem); /* "12:00" AM and PM differ */
    if (strcmp(shown, clock_face.time)) {
        snprintf(clock_face.time, sizeof(clock_face.time), "%s", shown);
        draw_big_clock(now, meridiem);
        lv_label_set_text(clock_face.date, time_service_date_text());
    }
    /* One version read before the copy: a line that lands after it bumps the version again and is drawn next tick. */
    const uint32_t version = deck_model_ambient_version();
    if (clock_face.line_version == version) return;
    char line[DECK_AMBIENT_MAX + 1];
    deck_model_ambient(line, sizeof(line));
    lv_label_set_text(clock_face.line, line);
    show_weather_icon(line);
    clock_face.line_version = version;
}
void update_ambient() {
    const int request = deck_model_take_screen_request();
    /* The clock comes up with its time, date and weather set, in strips: it has many tiles. */
    const bool coming = request == DECK_SCREEN_AMBIENT && lv_screen_active() != ambient && !booting();
    if (coming) marks_off(ambient);
    if (request == DECK_SCREEN_AMBIENT)
        show_ambient(true);
    else if (request == DECK_SCREEN_DECK)
        show_ambient(false);
    if (deck_model_screen() == DECK_SCREEN_AMBIENT) fill_ambient();
    if (coming) {
        lv_obj_update_layout(ambient);
        marks_on(ambient);
        draw_in_strips(ambient);
    }
}
static void touched(lv_event_t *) {
    if (deck_model_screen() != DECK_SCREEN_AMBIENT) return;
    show_ambient(false);
    deck_model_note_touch_return();
    deck_model_request_wake(); /* the waking touch only wakes */
}
void build_ambient() {
    constexpr int ClockH = 7 * 44 - 6, DateGap = 40, LineGap = 24, LineH = 75, IconPx = 75;
    const lv_font_t *font = &fq_font_dejavu_34;
    const int date_h = lv_font_get_line_height(font);
    ambient = lv_obj_create(nullptr);
    flat(ambient, Bg);
    /* The clock (7 rows of 44 px), the date and the weather as one group, centred on the screen. */
    clock_face.y = (H - (ClockH + DateGap + date_h + LineGap + LineH)) / 2;
    const int date_y = clock_face.y + ClockH + DateGap;
    clock_face.tiles = box(ambient, 0, clock_face.y, W, ClockH, 0, Bg);
    clock_face.meridiem = label(ambient, "", 0, 0, LV_SIZE_CONTENT, &fq_font_dejavu_bold_50, Soft);
    clock_face.date = centered(label(ambient, "", 0, date_y, W, font, Soft));
    /* The weather: an icon and the host's line side by side, centred together. */
    auto *row = clear_box(ambient, 0, date_y + date_h + LineGap, W, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(row, 20, 0);
    clock_face.icon = centered(label(row, "", 0, 0, IconPx + 4, lucide(IconPx), Soft));
    lv_obj_set_hidden(clock_face.icon, true);
    clock_face.line = label(row, "", 0, 0, LV_SIZE_CONTENT, font, Soft);
    lv_obj_set_style_max_width(clock_face.line, W - 250, 0);
    lv_label_set_long_mode(clock_face.line, LV_LABEL_LONG_WRAP); /* a long weather line wraps */
    on(ambient, {LV_EVENT_PRESSED}, touched);
}
} // namespace ui
