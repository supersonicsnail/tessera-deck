/* The boot screen: the mark builds itself and its amber tile breaks loose, the wordmark switches on column by column,
 * then the logo fades out and the keys replace it. One object draws the logo, so each frame redraws only that strip. */
#include "ui.h"
#include "screens.h"
#include <cctype>
#include <cmath>
#include <cstdio>

namespace ui {
constexpr int32_t WordMs = 700, OutMs = 1250, EndMs = 1400;
constexpr int Margin = 8;              /* around the logo's box, for the tiles' overshoot */
constexpr uint32_t Foot = 0x465258;    /* the version line: there if you look, quieter than any real text */
static const char *const Word[7][7] = {/* TESSERA on the clock's 5 x 7 grid, as in docs/images/logo.svg */
                                       {"11111", "00100", "00100", "00100", "00100", "00100", "00100"},
                                       {"11111", "10000", "10000", "11110", "10000", "10000", "11111"},
                                       {"01111", "10000", "10000", "01110", "00001", "00001", "11110"},
                                       {"01111", "10000", "10000", "01110", "00001", "00001", "11110"},
                                       {"11111", "10000", "10000", "11110", "10000", "10000", "11111"},
                                       {"11110", "10001", "10001", "11110", "10100", "10010", "10001"},
                                       {"01110", "10001", "10001", "11111", "10001", "10001", "10001"}};
static struct {
    lv_obj_t *screen = nullptr, *version = nullptr;
    int32_t ms = 0;
} boot;
bool booting() { return boot.screen; }

static float progress(int32_t t, int32_t from, int32_t to) {
    return t <= from ? 0 : t >= to ? 1 : static_cast<float>(t - from) / (to - from);
}
static float ease_out(float t) { return 1 - (1 - t) * (1 - t) * (1 - t); }
static float ease_in_out(float t) { return t < .5f ? 4 * t * t * t : 1 - std::pow(2 - 2 * t, 3.f) / 2; }
/* Overshoots by about 9% before it settles */
static float back_out(float t) {
    t -= 1;
    return 1 + 2.6f * t * t * t + 1.6f * t * t;
}
static float faded() { return 1 - ease_in_out(progress(boot.ms, OutMs, EndMs)); } /* 1, then down to the background */
static void draw_logo(lv_event_t *event) {
    const int32_t t = boot.ms;
    const float shown = faded();
    if (shown <= 0) return;
    lv_layer_t *layer = lv_event_get_layer(event);
    lv_area_t area;
    lv_obj_get_coords(lv_event_get_current_target_obj(event), &area);
    /* The logo's 308 x 60 box at 2.5 pixels a unit, laid on whole pixels like the clock: every dot the same size and
     * gap. */
    const int left = area.x1 + Margin, top = area.y1 + Margin;
    auto px = [](float units) { return static_cast<int>(std::lround(units * 2.5f)); };
    lv_draw_rect_dsc_t dsc;
    lv_draw_rect_dsc_init(&dsc);
    auto square = [&](float cx, float cy, float size, float radius,
                      uint32_t color) { /* `size` pixels wide, centred on (cx, cy) */
                                        if (size < 1) return;
                                        auto whole = [](float v) { return static_cast<int32_t>(std::lround(v)); };
                                        const int32_t x = whole(cx - size / 2), y = whole(cy - size / 2),
                                                      side = whole(size);
                                        const lv_area_t at = {x, y, x + side - 1, y + side - 1};
                                        dsc.bg_color = lv_color_hex(mix(Bg, color, shown));
                                        dsc.radius = whole(LV_MIN(radius, size / 2));
                                        lv_draw_rect(layer, &dsc, &at);
    };
    /* The mark: eight tiles pop in one after another, then the amber one pops into the grid and breaks loose. */
    const int pitch = px(16), tile = pitch - px(3);
    for (int i = 0; i < 8; ++i) {
        const int cell = i < 2 ? i : i + 1, row = cell / 3, col = cell % 3;
        const float k = back_out(progress(t, 50 + i * 40, 350 + i * 40));
        square(left + px(4) + col * pitch + tile / 2.f, top + px(8) + row * pitch + tile / 2.f, tile * k, px(4) * k,
               sweep((row + col) / 4.f));
    }
    const float k = back_out(progress(t, 370, 670)), loose = ease_out(progress(t, 720, 870)), amber = px(12);
    square(left + px(36 + 2 * loose) + amber / 2, top + px(8 - 4 * loose) + amber / 2, amber * k, px(4) * k, Amber);
    /* The wordmark: its columns switch on left to right while the amber tile settles. */
    const int step = px(6), dot = step - px(1), letter_step = 5 * step + px(2);
    for (int letter = 0; letter < 7; ++letter)
        for (int col = 0; col < 5; ++col) {
            const float along = (32 * letter + 6 * col) / 216.f;
            if (t < WordMs + static_cast<int32_t>(along * 350)) continue;
            const float x = left + px(82) + letter * letter_step + col * step + dot / 2.f;
            for (int row = 0; row < 7; ++row)
                if (Word[letter][row][col] == '1')
                    square(x, top + px(9) + row * step + dot / 2.f, dot, px(2), sweep(along));
        }
}
static void frame(void *logo, int32_t ms) {
    boot.ms = ms;
    lv_obj_invalidate(static_cast<lv_obj_t *>(logo));
    if (boot.version) set_text_color(boot.version, mix(Bg, Foot, progress(ms, WordMs, WordMs + 200) * faded()));
}
static void done(lv_anim_t *) {
    /* The logo has faded to the background, so the keys simply replace it: a fade would redraw the whole screen twice a
     * step, four or five visible jumps on the panel. The ambient clock wins if the host asked for it meanwhile. */
    lv_obj_t *old = boot.screen;
    boot.screen = boot.version = nullptr;
    lv_screen_load(deck_model_screen() == DECK_SCREEN_AMBIENT ? ambient : screen);
    lv_obj_delete_async(old);
}
} // namespace ui

using namespace ui;
extern "C" void ui_boot_start(void) {
    if (!screen || boot.screen) return;
    constexpr int LogoW = 770, LogoH = 150;
    boot.screen = lv_obj_create(nullptr);
    flat(boot.screen, Bg);
    auto *logo = clear_box(boot.screen, (W - LogoW) / 2 - Margin, (H - LogoH) / 2 - 5 - Margin, LogoW + 2 * Margin,
                           LogoH + 2 * Margin);
    on(logo, {LV_EVENT_DRAW_MAIN}, draw_logo);
    if (isdigit(static_cast<unsigned char>(firmware_version[0]))) { /* "unknown" is not worth a line */
        char text[40];
        snprintf(text, sizeof(text), "v%s", firmware_version);
        boot.version = centered(label(boot.screen, text, 0, 0, W, &fq_font_dejavu_20, Bg));
        lv_obj_set_y(boot.version, H - 40 - ascent(boot.version));
    }
    lv_screen_load(boot.screen);
    lv_anim_t anim;
    lv_anim_init(&anim);
    lv_anim_set_var(&anim, logo);
    lv_anim_set_exec_cb(&anim, frame);
    lv_anim_set_values(&anim, 0, EndMs);
    lv_anim_set_duration(&anim, EndMs);
    lv_anim_set_completed_cb(&anim, done);
    lv_anim_start(&anim);
}
