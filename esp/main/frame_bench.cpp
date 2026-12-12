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
#include <cstring>
#include <vector>

#include "bsp/esp-bsp.h"
#include "cJSON.h"
#include "deck_model.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lvgl.h"
#include "ui.h"

namespace {

constexpr int kRuns = 7;
constexpr int kSettleMs = 400;  // the UI applies a screen request on its own timer, then finishes any animation

struct Timing {
    double median_ms = 0, best_ms = 0, worst_ms = 0, scan_wait_ms = 0;
};

#ifdef ESP_PLATFORM
struct RefrReq {
    SemaphoreHandle_t done = nullptr;
    int64_t elapsed_us = 0;
    uint64_t wait_us = 0;
};

void run_one_refr(void *arg)
{
    auto *req = static_cast<RefrReq *>(arg);
    lv_obj_invalidate(lv_screen_active());
    const uint64_t wait_before = bsp_display_scan_wait_us();
    const int64_t start = esp_timer_get_time();
    lv_refr_now(nullptr);
    req->elapsed_us = esp_timer_get_time() - start;
    req->wait_us = bsp_display_scan_wait_us() - wait_before;
    xSemaphoreGive(req->done);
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
            RefrReq req{done, 0, 0};
            lv_async_call(run_one_refr, &req);
            bsp_display_unlock();
            while (xSemaphoreTake(done, pdMS_TO_TICKS(500)) != pdTRUE) {
                esp_task_wdt_reset();
            }
            esp_task_wdt_reset();
            bsp_display_lock(0);
            times.push_back(req.elapsed_us);
            waited += req.wait_us;
            continue;
        }
#endif
        lv_obj_invalidate(lv_screen_active());
        const uint64_t wait_before = bsp_display_scan_wait_us();
        const int64_t start = esp_timer_get_time();
        lv_refr_now(nullptr);
        times.push_back(esp_timer_get_time() - start);
        waited += bsp_display_scan_wait_us() - wait_before;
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

    char *text = cJSON_PrintUnformatted(report);
    std::string out = text ? text : "{}";
    cJSON_free(text);
    cJSON_Delete(report);
    return out;
}

std::string frame_bench_redraw(int runs, bool dry)
{
    if (runs < 1 || runs > 200) runs = 10;
    if (!bsp_display_lock(2000)) return "{\"error\":\"UI busy\"}";
    const Timing timing = time_refreshes(dry, runs);
    bsp_display_unlock();
    cJSON *item = timing_json(timing);
    char *text = cJSON_PrintUnformatted(item);
    std::string out = text ? text : "{}";
    cJSON_free(text);
    cJSON_Delete(item);
    return out;
}
