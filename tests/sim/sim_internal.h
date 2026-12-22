// Shared between the virtual panel's own files (not the firmware's).
#pragma once
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

struct SimTaskStack {
    std::string name;
    uint32_t requested;   // bytes the firmware asked for (the P4's stack)
    size_t allocated;     // bytes given here: requested x SIM_STACK_FACTOR, at least 16 KB
    size_t used;          // high-water mark on this PC
    int core, priority;
    bool running;
};

void sim_runtime_init();
void sim_perf_init();         // SIM_PERF=1: count this thread's instructions (first thing in main)
int64_t sim_instructions();  // instructions run by all threads so far (0 without SIM_PERF)
void sim_ota_boot();
std::string sim_ota_state();
void sim_link_start(int fd);
void sim_wdt_start();
void sim_wdt_jump(const std::function<void()> &move);
void sim_wdt_remove_current();
void sim_clock_set(double speed, int frozen);  // speed <= 0 keeps it; frozen -1 keeps it
void sim_clock_advance(int64_t us);
void sim_clock_info(double *speed, bool *frozen, int64_t *wall_base_us);
std::map<std::string, int64_t> sim_counters();
void sim_counters_reset();
void sim_fault_arm(const std::string &name, int count);
std::map<std::string, int> sim_faults();
std::vector<SimTaskStack> sim_task_stacks();

// Hardware models (sim_hw.cpp).
struct SimHwState {
    int backlight = -1;       // register 0x96 of the screen's MCU, 0-255; -1 before the first write
    int panel_power = -1;     // register 0x95
    bool panel_on = false, panel_sleeping = false;
    int touch_address = 0;    // where the GT9271 answered, 0 if not
    int dsi_lanes = 0, dsi_lane_mbps = 0, ldo_mv = 0, ldo_channel = -1;
    int dpi_clock_mhz = 0, num_fbs = 0, color_bits = 0;
    double refresh_hz = 0;    // from the DPI clock and timing
    double dsi_load = 0;      // pixel data rate / lane capacity; above 1 the link cannot carry the picture
    int rotation = 0;         // the LVGL display's rotation in degrees
    bool sw_rotate = false, avoid_tearing = false, double_buffer = false;
    uint32_t draw_buffer_px = 0;
    int gdma_prio[2] = {-1, -1};
};
SimHwState sim_hw_state();
void sim_touch_set(const std::vector<std::pair<int, int>> &points);  // raw GT9271 points (800 x 1280 portrait)
bool sim_screenshot(const std::string &path);                       // RGB565 frame buffer, 800 x 1280, little endian
std::string sim_frame_stats_json(bool reset);
std::string sim_redraw_bench(int count);
bool sim_lvgl_settled(int timeout_ms);    // until the LVGL task sleeps on the panel clock with nothing due now  // the active screen redrawn whole count times: instructions, time
void sim_frame_stats_reset();
std::string sim_ui_text();
std::string sim_ui_tree(bool all);
void sim_hw_init();
