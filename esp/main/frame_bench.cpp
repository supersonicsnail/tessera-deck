// FQ_BENCH (frame_bench.h). Each screen is brought to the front, then redrawn whole several times:
//   - "frame": as the panel shows it. LVGL draws the stripes already turned to the panel (turned_draw.c), they are
//     copied into the hidden frame buffer, the buffers swap at the end of a scan. "scanWait" is the part spent waiting
//     for the panel to finish showing the previous frame (up to one refresh).
//   - "draw": LVGL's drawing alone, nothing sent to the frame buffers (frame_pipe dry run).
//   - "uprightFrame", "uprightDraw": the same with the old path, stripes drawn upright and turned by the PPA, to see
//     what drawing turned gains (or costs) on the board.
// 16.7 ms is one refresh at 60 Hz: a screen whose "frame" stays under it can be redrawn from scratch at 60 fps.
#include "frame_bench.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include "bsp/esp-bsp.h"
#include "cJSON.h"
#include "deck_model.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "link/host_link.h"
#include "lvgl.h"
#include "ui.h"

namespace {

constexpr int kRuns = 7;
constexpr int kSettleMs = 400;  // the UI applies a screen request on its own timer, then finishes any animation

struct Timing {
    double median_ms = 0, best_ms = 0, worst_ms = 0, scan_wait_ms = 0;
};

struct Redraw {
    int64_t elapsed_us = 0;
    uint64_t wait_us = 0;
};

Redraw redraw_once()
{
    lv_obj_invalidate(lv_screen_active());
    const uint64_t wait_before = bsp_display_scan_wait_us();
    const int64_t start = esp_timer_get_time();
    lv_refr_now(nullptr);
    return {esp_timer_get_time() - start, bsp_display_scan_wait_us() - wait_before};
}

#ifdef ESP_PLATFORM
struct RedrawRequest {
    SemaphoreHandle_t done = nullptr;
    Redraw result;
};

void run_redraw(void *arg)
{
    auto *request = static_cast<RedrawRequest *>(arg);
    request->result = redraw_once();
    xSemaphoreGive(request->done);
}
#endif

// Whole-screen refreshes, timed one by one on the LVGL task (Core 0, matching real UI frames). Call with the display lock held.
Timing time_refreshes(bool dry, int runs = kRuns)
{
    std::vector<int64_t> times;
    uint64_t waited = 0;
#ifdef ESP_PLATFORM
    SemaphoreHandle_t done = xSemaphoreCreateBinary();
#endif
    bsp_display_set_dry_run(dry);
    for (int i = 0; i < runs; ++i) {
#ifdef ESP_PLATFORM
        if (done) {
            RedrawRequest request{done, {}};
            lv_async_call(run_redraw, &request);
            bsp_display_unlock();
            while (xSemaphoreTake(done, pdMS_TO_TICKS(500)) != pdTRUE) {
                esp_task_wdt_reset();
            }
            esp_task_wdt_reset();
            bsp_display_lock(0);
            times.push_back(request.result.elapsed_us);
            waited += request.result.wait_us;
            continue;
        }
#endif
        const Redraw redraw = redraw_once();
        times.push_back(redraw.elapsed_us);
        waited += redraw.wait_us;
        esp_task_wdt_reset();
        bsp_display_unlock();
        vTaskDelay(pdMS_TO_TICKS(5));
        bsp_display_lock(0);
    }
#ifdef ESP_PLATFORM
    if (done) vSemaphoreDelete(done);
#endif
    bsp_display_set_dry_run(false);
    if (dry) {  // the glass still shows the last real frame: bring the frame buffers back in step with the screen
        lv_obj_invalidate(lv_screen_active());
        lv_refr_now(nullptr);
    }
    std::sort(times.begin(), times.end());
    Timing timing;
    timing.median_ms = times[times.size() / 2] / 1000.0;
    timing.best_ms = times.front() / 1000.0;
    timing.worst_ms = times.back() / 1000.0;
    timing.scan_wait_ms = waited / 1000.0 / runs;
    return timing;
}

cJSON *timing_json(const Timing &timing)
{
    cJSON *item = cJSON_CreateObject();
    cJSON_AddNumberToObject(item, "ms", timing.median_ms);
    cJSON_AddNumberToObject(item, "bestMs", timing.best_ms);
    cJSON_AddNumberToObject(item, "worstMs", timing.worst_ms);
    cJSON_AddNumberToObject(item, "scanWaitMs", timing.scan_wait_ms);
    return item;
}

std::string print_and_delete(cJSON *object)
{
    char *text = cJSON_PrintUnformatted(object);
    std::string out = text ? text : "{}";
    cJSON_free(text);
    cJSON_Delete(object);
    return out;
}

void settle()
{
    esp_task_wdt_reset();
    vTaskDelay(pdMS_TO_TICKS(kSettleMs));
    esp_task_wdt_reset();
}

}  // namespace

std::string frame_bench_run()
{
    cJSON *report = cJSON_CreateObject();
    /* One scan of the panel: the time a frame may take for a locked frame rate. */
    const float hz = bsp_display_refresh_hz();
    cJSON_AddNumberToObject(report, "budgetMs", 1000.0 / (hz > 0 ? hz : 60));
    cJSON_AddNumberToObject(report, "refreshHz", hz);
    const bool turned = bsp_display_draws_turned();
    cJSON_AddBoolToObject(report, "turned", turned);

    struct Scene {
        const char *name;
        int view;            // rail screen, or -1 for the ambient clock
    };
    // The T3 screen is left out: without the host it shows only its empty state. The status screen covers a
    // text-heavy screen.
    static const Scene scenes[] = {{"keys", 0}, {"mixer", 2}, {"status", 3}, {"ambient", -1}};
    cJSON *screens = cJSON_AddArrayToObject(report, "screens");
    for (const Scene &scene : scenes) {
        if (scene.view >= 0) {
            deck_model_request_screen(DECK_SCREEN_DECK);
            deck_model_request_view(scene.view);
        } else {
            deck_model_request_screen(DECK_SCREEN_AMBIENT);
        }
        settle();
        if (!bsp_display_lock(2000)) {
            cJSON_AddStringToObject(report, "error", "UI busy");
            break;
        }
        // The screen really on the glass ("ambient", or the rail screen's name), to catch a request the UI ignored.
        static char status[512];
        std::string shown = "?";
        if (ui_debug_visible_text(status, sizeof(status)) == 0) {
            if (cJSON *parsed = cJSON_Parse(status)) {
                const cJSON *on = cJSON_GetObjectItemCaseSensitive(parsed, "screen");
                const cJSON *view = cJSON_GetObjectItemCaseSensitive(parsed, "view");
                if (cJSON_IsString(on) && !strcmp(on->valuestring, "ambient")) {
                    shown = "ambient";
                } else if (cJSON_IsString(view)) {
                    shown = view->valuestring;
                }
                cJSON_Delete(parsed);
            }
        }
        cJSON *item = cJSON_CreateObject();
        cJSON_AddStringToObject(item, "screen", scene.name);
        cJSON_AddStringToObject(item, "shown", shown.c_str());
        cJSON_AddItemToObject(item, "frame", timing_json(time_refreshes(false)));
        cJSON_AddItemToObject(item, "draw", timing_json(time_refreshes(true)));
        if (turned) {
            bsp_display_set_turned(false);
            cJSON_AddItemToObject(item, "uprightFrame", timing_json(time_refreshes(false)));
            cJSON_AddItemToObject(item, "uprightDraw", timing_json(time_refreshes(true)));
            bsp_display_set_turned(true);
            lv_refr_now(nullptr);
        }
        bsp_display_unlock();
        cJSON_AddItemToArray(screens, item);
    }
    deck_model_request_screen(DECK_SCREEN_DECK);
    deck_model_request_view(0);
    settle();

    // The PPA, DMA and CPU tests run with LVGL stopped, so nothing else uses the PPA or draws meanwhile.
    static char memory[1536];
    if (bsp_display_lock(2000)) {
        (void)bsp_display_bench_memory(memory, sizeof(memory));
        bsp_display_unlock();
        cJSON *parsed = cJSON_Parse(memory);
        cJSON_AddItemToObject(report, "memory", parsed ? parsed : cJSON_CreateString(memory));
    } else {
        cJSON_AddStringToObject(report, "memory", "UI busy");
    }

    return print_and_delete(report);
}

std::string frame_bench_redraw(int runs, bool dry)
{
    if (runs < 1 || runs > 200) runs = 10;
    if (!bsp_display_lock(2000)) return "{\"error\":\"UI busy\"}";
    const Timing timing = time_refreshes(dry, runs);
    bsp_display_unlock();
    return print_and_delete(timing_json(timing));
}

// ---- the FQ_ console commands: for speed tests and tests/, never sent by the host ----

namespace {

// FQ_SWIPE <x0> <y0> <x1> <y1> <move ms> [hold ms]: a finger played back.
void swipe_command(const char *args)
{
    int x0, y0, x1, y1, move_ms, hold_ms = 0;
    const bool ok = sscanf(args, "%d %d %d %d %d %d", &x0, &y0, &x1, &y1, &move_ms, &hold_ms) >= 5 && move_ms >= 0 &&
                    hold_ms >= 0 &&
                    bsp_touch_inject(x0, y0, x1, y1, static_cast<uint32_t>(move_ms), static_cast<uint32_t>(hold_ms));
    link_printf("FQ_SWIPE %s\n", ok ? "OK" : "INVALID");
}

void dump_profile()
{
    constexpr int kPerLine = 256;
    for (int core = 0; core < 2; ++core) {
        const uint32_t *pcs = nullptr;
        const int n = bsp_prof_samples(core, &pcs);
        for (int at = 0; at < n; at += kPerLine) {
            char chunk[kPerLine * 9 + 32];
            int len = snprintf(chunk, sizeof(chunk), "FQ_PROF c%d", core);
            for (int i = at; i < n && i < at + kPerLine; ++i)
                len += snprintf(chunk + len, sizeof(chunk) - len, " %08x", static_cast<unsigned>(pcs[i]));
            link_printf("%s\n", chunk);
            host_link_flush();
        }
    }
    link_printf("FQ_PROF END\n");
}

// FQ_PROF start | stop | dump
void profile_command(const char *what)
{
    if (!strcmp(what, "start")) {
        link_printf("FQ_PROF %s\n", bsp_prof_start() ? "OK" : "NONE");
    } else if (!strcmp(what, "stop")) {
        bsp_prof_stop();
        link_printf("FQ_PROF OK\n");
    } else if (!strcmp(what, "dump")) {
        dump_profile();
    } else {
        link_printf("FQ_PROF INVALID\n");
    }
}

// 256 events of the LVGL timeline from `from`, then the names of the tags and tasks in them.
void dump_timeline(int from)
{
    constexpr int kPerLine = 32;
    EXT_RAM_BSS_ATTR static uint32_t names[512];
    int named = 0;
    const uint32_t *words = nullptr;
    const int n = bsp_tl_events(&words);
    const int upto = std::min(n, from + 256);
    for (int at = std::max(from, 0); at < upto; at += kPerLine) {
        char chunk[kPerLine * 36 + 32];
        int len = snprintf(chunk, sizeof(chunk), "FQ_TL e");
        for (int i = at; i < upto && i < at + kPerLine; ++i) {
            const uint32_t *e = words + 4 * i;
            len += snprintf(chunk + len, sizeof(chunk) - len, " %08x %08x %08x %x", static_cast<unsigned>(e[0]),
                            static_cast<unsigned>(e[1]), static_cast<unsigned>(e[2]), static_cast<unsigned>(e[3]));
            for (int k = 1; k <= ((e[3] & 0x100u) ? 1 : 2); ++k)  // a value event's task word is the value
                if (named < 512 && std::find(names, names + named, e[k]) == names + named) names[named++] = e[k];
        }
        link_printf("%s\n", chunk);
        host_link_flush();
    }
#ifndef SIM_SDKCONFIG
    for (int j = 0; j < named; ++j) {  // tags are strings in flash; tasks (in RAM) have names
        const uint32_t a = names[j];
        const char *text = "?";
        if (a >= 0x4FF00000u && a < 0x4FFC0000u) {  // internal RAM: a task (TCBs live there)
            text = pcTaskGetName((TaskHandle_t)(uintptr_t)a);
        } else if (a >= 0x40000000u && a < 0x4C000000u) {  // flash, or rodata copied to PSRAM
            text = (const char *)(uintptr_t)a;
        }
        link_printf("FQ_TL s %08x %.48s\n", static_cast<unsigned>(a), text ? text : "?");
    }
#endif
    link_printf("FQ_TL END %d %d\n", upto, n);
}

// FQ_TL start | stop | dump <from>
void timeline_command(const char *what)
{
    if (!strcmp(what, "start")) {
        link_printf("FQ_TL %s\n", bsp_tl_start() ? "OK" : "NONE");
    } else if (!strcmp(what, "stop")) {
        bsp_tl_stop();
        link_printf("FQ_TL OK\n");
    } else if (!strncmp(what, "dump", 4)) {
        int from = 0;
        sscanf(what + 4, "%d", &from);
        dump_timeline(from);
    } else {
        link_printf("FQ_TL INVALID\n");
    }
}

// FQ_FLUSH (PPA flush shapes) or FQ_COPY (PSRAM to PSRAM copies)
void copy_command(const char *name, bool flush)
{
    EXT_RAM_BSS_ATTR static char out[1024];
    out[0] = '\0';
    if (bsp_display_lock(2000)) {
        if (flush) {
            bsp_display_bench_flush(out, sizeof(out));
            lv_obj_invalidate(lv_screen_active());
        } else {
            bsp_display_bench_copy(out, sizeof(out));
        }
        bsp_display_unlock();
    }
    link_printf("%s %s\n", name, out);
}

// FQ_TRACE: the frames shown since the last FQ_TRACE.
void trace_command()
{
    constexpr size_t kSize = 256 * 64;
    char *json = static_cast<char *>(heap_caps_malloc(kSize, MALLOC_CAP_SPIRAM));
    if (json) bsp_display_trace_json(json, kSize);
    link_printf("FQ_TRACE %s\n", json ? json : "[]");
    heap_caps_free(json);
}

void ui_status_command()
{
    constexpr size_t kSize = 4096;
    char *labels = static_cast<char *>(heap_caps_malloc(kSize, MALLOC_CAP_SPIRAM));
    int screen = -1;
    if (labels && bsp_display_lock(200)) {
        screen = ui_debug_visible_text(labels, kSize);
        bsp_display_unlock();
    }
    cJSON *status = cJSON_CreateObject();
    cJSON_AddNumberToObject(status, "screen", screen);
    cJSON_AddStringToObject(status, "labels", screen >= 0 ? labels : "UI busy");
    link_printf("FQ_UI_STATUS %s\n", print_and_delete(status).c_str());
    heap_caps_free(labels);
}

}  // namespace

bool frame_bench_command(const char *line)
{
    if (strncmp(line, "FQ_", 3)) return false;
    if (!strcmp(line, "FQ_BENCH")) {
        link_printf("FQ_BENCH %s\n", frame_bench_run().c_str());
    } else if (!strncmp(line, "FQ_REDRAW", 9)) {  // FQ_REDRAW [runs] [dry]
        int runs = 10;
        sscanf(line + 9, "%d", &runs);
        link_printf("FQ_REDRAW %s\n", frame_bench_redraw(runs, strstr(line, "dry") != nullptr).c_str());
    } else if (!strncmp(line, "FQ_SWIPE ", 9)) {
        swipe_command(line + 9);
    } else if (!strncmp(line, "FQ_PROF ", 8)) {
        profile_command(line + 8);
    } else if (!strncmp(line, "FQ_TL ", 6)) {
        timeline_command(line + 6);
    } else if (!strcmp(line, "FQ_FLUSH") || !strcmp(line, "FQ_COPY")) {
        copy_command(line, line[3] == 'F');
    } else if (!strcmp(line, "FQ_TRACE")) {
        trace_command();
    } else if (!strcmp(line, "FQ_UI_STATUS")) {
        ui_status_command();
    }
    return true;
}
