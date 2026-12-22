// Frame bench: the panel's UI (esp/main/ui) and LVGL with the firmware's own configuration, drawing real frames in
// one thread, the way the panel's draw thread does: RGB565, 1280 x 800, partial buffers, each flushed area turned
// into an 800 x 1280 portrait frame buffer. No virtual panel, no serial line, no clocks of its own: what it measures
// is drawing work only, so a profiler (gprof here, an instruction counter for the RISC-V build) sees nothing else.
//
//   frame_bench [rounds]       prints one line of JSON: microseconds per full redraw and per page flip
//
// A "page flip" is what a folder key does: a new layout of 28 keys with icons replaces the old one and is drawn.
#include <lvgl.h>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include "deck_model.h"
#include "ui/ui.h"

#ifndef FRAME_BENCH_NOW_US  // the RISC-V build counts instructions instead
static int64_t now_us() {
    return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
#define FRAME_BENCH_NOW_US now_us
#define FRAME_BENCH_UNIT "us"
#else
extern "C" int64_t FRAME_BENCH_NOW_US(void);
#endif

static uint32_t tick = 10000;
uint32_t millis() { return tick; }
extern "C" int64_t esp_timer_get_time() { return static_cast<int64_t>(tick) * 1000; }
extern "C" const char *time_service_time_text() { return "14:32"; }
extern "C" const char *time_service_date_text() { return "Tue 20 Oct 2026"; }
extern "C" int time_service_today() { return 20261020; }
extern "C" const char *time_service_meridiem() { return ""; }

static constexpr int W = 1280, H = 800, StripeRows = 240;
static uint16_t *frame_buffer;  // the panel's own orientation, 800 x 1280
static int64_t flushed_px = 0;

static bool rotate = false;
static void flush(lv_display_t *display, const lv_area_t *area, uint8_t *data) {
    // Turning the area into the portrait frame buffer is the PPA's job on the board, not the CPU's: counted only with
    // FRAME_BENCH_ROTATE=1.
    const int w = lv_area_get_width(area), h = lv_area_get_height(area);
    const auto *src = reinterpret_cast<const uint16_t *>(data);
    if (rotate)
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) frame_buffer[static_cast<size_t>(W - 1 - (area->x1 + x)) * H + area->y1 + y] = src[y * w + x];
    flushed_px += static_cast<int64_t>(w) * h;
    lv_display_flush_ready(display);
}

static void timers(int rounds) {
    for (int i = 0; i < rounds; ++i) { tick += 40; lv_tick_inc(40); lv_timer_handler(); }
}

static std::string page_json(int page) {
    static const char *icons[] = {"lc:e038", "lc:e0e8", "lc:e10b", "lc:e1d2", "lc:e22b", "lc:e35f", "lc:e4a8"};
    std::string json = "{\"grid\":[7,4],\"buttons\":[";
    for (int i = 1; i <= 28; ++i) {
        char item[200];
        snprintf(item, sizeof(item), "%s{\"id\":%d,\"label\":\"%s %d\",\"icon\":\"%s\",\"color\":\"%s\"}", i > 1 ? "," : "", i,
                 page ? "Page" : "Key", i, icons[(i + page) % 7], (i + page) % 2 ? "#35D07F" : "#4DA3FF");
        json += item;
    }
    return json + "]}";
}

static bool show(const std::string &json) {
    static deck_button_t buttons[DECK_MAX_BUTTONS];
    int count = 0;
    memset(buttons, 0, sizeof(buttons));
    if (!deck_model_buttons_from_json(json.c_str(), buttons, DECK_MAX_BUTTONS, &count)) return false;
    return deck_model_replace_buttons(buttons, count);
}

int main(int argc, char **argv) {
    const int rounds = argc > 1 ? atoi(argv[1]) : 20;
    const char *only = argc > 2 ? argv[2] : "";  // "redraw" or "flip": profile one of them
    rotate = getenv("FRAME_BENCH_ROTATE") != nullptr;
    static std::vector<uint16_t> stripe_a(W * StripeRows), stripe_b(W * StripeRows), fb(W * H);
    frame_buffer = fb.data();
    lv_init();
    lv_tick_set_cb(millis);
    lv_display_t *display = lv_display_create(W, H);
    lv_display_set_color_format(display, LV_COLOR_FORMAT_RGB565);
    lv_display_set_buffers(display, stripe_a.data(), stripe_b.data(), W * StripeRows * 2, LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(display, flush);
    lv_tick_inc(tick);
    deck_model_init();
    static const deck_grid_t offered[] = {{7, 4}};
    deck_model_offer_grids(offered, 1);
    deck_grid_t grid{};
    if (!deck_grid_parse("7x4", &grid) || !deck_model_set_grid(grid)) return 2;
    deck_model_note_host();
    ui_init();
    const std::string pages[2] = {page_json(0), page_json(1)};
    if (!show(pages[0])) { fprintf(stderr, "layout refused\n"); return 2; }
    deck_model_note_host();
    timers(4);
    lv_refr_now(nullptr);

    // Full redraws of the same keys: drawing alone.
    int64_t start = FRAME_BENCH_NOW_US();
    flushed_px = 0;
    for (int i = 0; i < (strcmp(only, "flip") ? rounds : 0); ++i) {
        lv_obj_invalidate(lv_screen_active());
        lv_refr_now(nullptr);
    }
    const int64_t redraw = (FRAME_BENCH_NOW_US() - start) / rounds;  // 0 when skipped
    const int64_t redraw_px = flushed_px / rounds;

    // Page flips: the new layout is taken in by the UI's update timer, the keys are rebuilt and drawn.
    start = FRAME_BENCH_NOW_US();
    flushed_px = 0;
    for (int i = 0; i < (strcmp(only, "redraw") ? rounds : 0); ++i) {
        if (!show(pages[(i + 1) % 2])) return 3;
        deck_model_note_host();
        timers(1);
        lv_refr_now(nullptr);
    }
    const int64_t flip = (FRAME_BENCH_NOW_US() - start) / rounds;
    const int64_t flip_px = flushed_px / rounds;
    printf("{\"rounds\":%d,\"full_redraw_" FRAME_BENCH_UNIT "\":%lld,\"full_redraw_px\":%lld,\"page_flip_" FRAME_BENCH_UNIT "\":%lld,"
           "\"page_flip_px\":%lld}\n", rounds,
           static_cast<long long>(redraw), static_cast<long long>(redraw_px), static_cast<long long>(flip),
           static_cast<long long>(flip_px));
    return 0;
}
