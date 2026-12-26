// Hardware models of the virtual panel: what esp/components/tessera_ws10/tessera_ws10.c talks to.
//
// - I2C bus 1 (GPIO7/8) with the screen's MCU at 0x45 (0x95 panel power, 0x96 backlight 0-255) and the GT9271 at
//   0x5D (or 0x14 with SIM_TOUCH_ADDR=0x14, or none with SIM_TOUCH_ADDR=none).
// - LDO3 for the DSI PHY, the DSI bus, its DBI command channel and the JD9365 panel. The driver's power writes to
//   0x45 are made here, as waveshare/esp_lcd_jd9365 does them, and they need the I2C bus to be open already.
// - The DPI panel's frame buffers (800 x 1280 portrait) and its end of scan at the refresh rate: a buffer handed over
//   with esp_lcd_panel_draw_bitmap goes on the glass at the next end of scan, which then calls on_frame_buf_complete.
//   Screenshots read the newest buffer handed over. A write into the buffer still on the glass counts as "tear_writes".
// - The PPA's scale-rotate-mirror: frame_pipe.c turns LVGL's landscape stripes into the back frame buffer with it, and
//   copies areas between the frame buffers. Done at once here, with the done callback as the board's interrupt calls it.
// - esp_lvgl_port: the LVGL task (a thread with a painted stack) and its recursive lock.
// - The touch input reads the GT9271 model's first point in raw panel coordinates; LVGL turns it with the display.
//
// Every step goes into trace.jsonl, so tests can check the bring-up order and values against docs/WS10.md.
#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <time.h>
#include <vector>

#include "sim.h"
#include "sim_internal.h"
#include "driver/ppa.h"
#include "esp_private/async_memcpy_dma2d.h"
#include "esp_lcd_mipi_dsi.h"
#include "lvgl_private.h"  // the display's draw buffers, for the state answer
#include "sdkconfig.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "driver/i2c_master.h"
#include "esp_ldo_regulator.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_jd9365.h"
#include "esp_lcd_touch_gt911.h"
#include "esp_lvgl_port.h"
#include "hal/axi_icm_ll.h"
#include "freertos/task.h"
#include "ui/ui.h"
#include "cJSON.h"
#include "bsp/esp-bsp.h"
#include "lvgl_private.h"  // lv_obj_class_t::name

namespace {
std::mutex hw_lock;
SimHwState hw;
std::vector<std::pair<int, int>> touch_points;
int64_t touch_changed_at = -1;  // panel time of the last touch change not yet followed by a finished frame
// Ends of scan, for the pacing statistics: how long after one a frame starts drawing.
std::atomic<int64_t> last_scan_us{-1};
std::atomic<int64_t> next_scan_us{-1};
std::atomic<uint64_t> scans_total{0};

int touch_model_address() {
    const char *addr = getenv("SIM_TOUCH_ADDR");
    if (!addr) return 0x5D;
    if (!strcmp(addr, "none")) return 0;
    return static_cast<int>(strtol(addr, nullptr, 0));
}
}  // namespace

SimHwState sim_hw_state() { std::lock_guard<std::mutex> hold(hw_lock); return hw; }

void sim_backlight_written(uint8_t level) {
    { std::lock_guard<std::mutex> hold(hw_lock); hw.backlight = level; }
    sim_count("backlight_writes", 1);
}
void sim_panel_power_written(uint8_t value) { std::lock_guard<std::mutex> hold(hw_lock); hw.panel_power = value; }

// ------------------------------------------------------------------------------------------------------------- I2C
struct sim_i2c_bus { int port, sda, scl; };
struct sim_i2c_dev { uint16_t address; uint32_t speed; };
static sim_i2c_bus *the_bus = nullptr;

extern "C" esp_err_t i2c_new_master_bus(const i2c_master_bus_config_t *config, i2c_master_bus_handle_t *ret) {
    if (the_bus) return ESP_ERR_INVALID_STATE;  // the port is taken, as ESP-IDF answers a second bus on port 1
    the_bus = new sim_i2c_bus{config->i2c_port, config->sda_io_num, config->scl_io_num};
    sim_trace("i2c_bus", "\"port\":%d,\"sda\":%d,\"scl\":%d,\"glitch\":%d", config->i2c_port, config->sda_io_num,
              config->scl_io_num, config->glitch_ignore_cnt);
    *ret = the_bus;
    return ESP_OK;
}

extern "C" esp_err_t i2c_master_bus_add_device(i2c_master_bus_handle_t bus, const i2c_device_config_t *config,
                                               i2c_master_dev_handle_t *ret) {
    if (!bus) return ESP_ERR_INVALID_ARG;
    *ret = new sim_i2c_dev{config->device_address, config->scl_speed_hz};
    sim_trace("i2c_device", "\"addr\":%d,\"hz\":%u", config->device_address, config->scl_speed_hz);
    return ESP_OK;
}

// A write to the screen's MCU. The real one may not answer (SIM_FAULTS=i2c_nack_45).
static esp_err_t screen_mcu_write(const uint8_t *data, size_t size) {
    sim_count("i2c_writes", 1);
    if (sim_fault("i2c_nack_45")) { sim_trace("i2c_nack", "\"addr\":69"); return ESP_FAIL; }
    if (size < 2) return ESP_ERR_INVALID_SIZE;
    sim_trace("i2c_write", "\"addr\":69,\"reg\":%d,\"value\":%d", data[0], data[1]);
    if (data[0] == 0x96) sim_backlight_written(data[1]);
    else if (data[0] == 0x95) sim_panel_power_written(data[1]);
    return ESP_OK;
}

extern "C" esp_err_t i2c_master_transmit(i2c_master_dev_handle_t dev, const uint8_t *data, size_t size, int) {
    if (!dev) return ESP_ERR_INVALID_ARG;
    if (dev->address == 0x45) return screen_mcu_write(data, size);
    sim_count("i2c_writes", 1);
    return dev->address == touch_model_address() ? ESP_OK : ESP_FAIL;
}

// ------------------------------------------------------------------------------------------------ power and DSI
struct sim_ldo { int channel, mv; };
struct sim_dsi_bus { int lanes, mbps; };
struct sim_lcd_io { int kind; int address; };  // kind 0: DBI over DSI, 1: I2C
// The driver's config structs live on the caller's stack, so the panel keeps copies of what it needs.
struct sim_lcd_panel {
    int32_t w, h;
    int num_fbs;
    std::vector<uint16_t> fbs[3];
    bool initialised;
    int shown = 0;   // the frame buffer on the glass
    int next = -1;   // handed over, on the glass from the next end of scan
    esp_lcd_dpi_panel_event_callbacks_t callbacks{};
    void *callback_ctx = nullptr;
    int fb_index(const void *p) const {  // which frame buffer `p` points into, -1 for none
        for (int i = 0; i < num_fbs; ++i) {
            const auto *base = reinterpret_cast<const uint8_t *>(fbs[i].data());
            if (p >= base && p < base + fbs[i].size() * 2) return i;
        }
        return -1;
    }
};
static sim_lcd_panel *the_panel = nullptr;
static std::mutex fb_lock;  // the frame buffers and the panel's scan state

extern "C" esp_err_t esp_ldo_acquire_channel(const esp_ldo_channel_config_t *config, esp_ldo_channel_handle_t *out) {
    sim_trace("ldo", "\"channel\":%d,\"mv\":%d", config->chan_id, config->voltage_mv);
    std::lock_guard<std::mutex> hold(hw_lock);
    if (hw.ldo_channel == config->chan_id) return ESP_ERR_INVALID_STATE;
    hw.ldo_channel = config->chan_id;
    hw.ldo_mv = config->voltage_mv;
    *out = new sim_ldo{config->chan_id, config->voltage_mv};
    return ESP_OK;
}
extern "C" esp_err_t esp_ldo_release_channel(esp_ldo_channel_handle_t chan) {
    if (chan) { std::lock_guard<std::mutex> hold(hw_lock); hw.ldo_channel = -1; hw.ldo_mv = 0; delete chan; }
    return ESP_OK;
}

extern "C" esp_err_t esp_lcd_new_dsi_bus(const esp_lcd_dsi_bus_config_t *config, esp_lcd_dsi_bus_handle_t *ret) {
    sim_trace("dsi_bus", "\"lanes\":%d,\"mbps\":%u", config->num_data_lanes, config->lane_bit_rate_mbps);
    {
        std::lock_guard<std::mutex> hold(hw_lock);
        if (hw.ldo_mv < 2500) return ESP_ERR_INVALID_STATE;  // the PHY has no power without LDO3 at 2.5 V
        hw.dsi_lanes = config->num_data_lanes;
        hw.dsi_lane_mbps = static_cast<int>(config->lane_bit_rate_mbps);
    }
    if (config->num_data_lanes < 1 || config->num_data_lanes > 2 || config->lane_bit_rate_mbps > 1500) return ESP_ERR_INVALID_ARG;
    *ret = new sim_dsi_bus{config->num_data_lanes, static_cast<int>(config->lane_bit_rate_mbps)};
    return ESP_OK;
}
extern "C" esp_err_t esp_lcd_del_dsi_bus(esp_lcd_dsi_bus_handle_t bus) { delete bus; return ESP_OK; }

extern "C" esp_err_t esp_lcd_new_panel_io_dbi(esp_lcd_dsi_bus_handle_t bus, const esp_lcd_dbi_io_config_t *config,
                                              esp_lcd_panel_io_handle_t *ret_io) {
    if (!bus) return ESP_ERR_INVALID_ARG;
    sim_trace("dbi_io", "\"vc\":%d,\"cmd_bits\":%d,\"param_bits\":%d", config->virtual_channel, config->lcd_cmd_bits,
              config->lcd_param_bits);
    *ret_io = new sim_lcd_io{0, 0};
    return ESP_OK;
}

extern "C" esp_err_t esp_lcd_new_panel_io_i2c(i2c_master_bus_handle_t bus, const esp_lcd_panel_io_i2c_config_t *config,
                                              esp_lcd_panel_io_handle_t *ret_io) {
    if (!bus) return ESP_ERR_INVALID_ARG;
    sim_trace("i2c_io", "\"addr\":%u,\"hz\":%u", config->dev_addr, config->scl_speed_hz);
    *ret_io = new sim_lcd_io{1, static_cast<int>(config->dev_addr)};
    return ESP_OK;
}
extern "C" esp_err_t esp_lcd_panel_io_del(esp_lcd_panel_io_handle_t io) { delete io; return ESP_OK; }

extern "C" esp_err_t esp_lcd_new_panel_jd9365(esp_lcd_panel_io_handle_t io, const esp_lcd_panel_dev_config_t *config,
                                              esp_lcd_panel_handle_t *ret_panel) {
    if (!io || io->kind != 0 || !config || !config->vendor_config) return ESP_ERR_INVALID_ARG;
    const auto *vendor = static_cast<const jd9365_vendor_config_t *>(config->vendor_config);
    const esp_lcd_dpi_panel_config_t *dpi = vendor->mipi_config.dpi_config;
    if (!dpi || !vendor->mipi_config.dsi_bus) return ESP_ERR_INVALID_ARG;
    const auto &t = dpi->video_timing;
    const double total = static_cast<double>(t.h_size + t.hsync_pulse_width + t.hsync_back_porch + t.hsync_front_porch) *
                         (t.v_size + t.vsync_pulse_width + t.vsync_back_porch + t.vsync_front_porch);
    const int bits = dpi->pixel_format == LCD_COLOR_FMT_RGB565 ? 16 : dpi->pixel_format == LCD_COLOR_FMT_RGB666 ? 18 : 24;
    {
        std::lock_guard<std::mutex> hold(hw_lock);
        hw.dpi_clock_mhz = static_cast<int>(dpi->dpi_clock_freq_mhz);
        hw.num_fbs = dpi->num_fbs;
        hw.color_bits = bits;
        hw.refresh_hz = dpi->dpi_clock_freq_mhz * 1e6 / total;
        hw.dsi_load = dpi->dpi_clock_freq_mhz * 1e6 * bits / (static_cast<double>(vendor->mipi_config.dsi_bus->lanes) *
                                                             vendor->mipi_config.dsi_bus->mbps * 1e6);
    }
    sim_trace("jd9365", "\"lanes\":%d,\"bpp\":%u,\"color_bits\":%d,\"reset_gpio\":%d,\"dpi_mhz\":%u,\"fbs\":%d,"
              "\"h\":[%u,%u,%u,%u],\"v\":[%u,%u,%u,%u],\"dma2d\":%d,\"refresh_hz\":%.2f",
              vendor->mipi_config.lane_num, config->bits_per_pixel, bits, config->reset_gpio_num, dpi->dpi_clock_freq_mhz,
              dpi->num_fbs, t.h_size, t.hsync_pulse_width, t.hsync_back_porch, t.hsync_front_porch, t.v_size,
              t.vsync_pulse_width, t.vsync_back_porch, t.vsync_front_porch, dpi->flags.use_dma2d,
              dpi->dpi_clock_freq_mhz * 1e6 / total);
    if (vendor->mipi_config.lane_num != vendor->mipi_config.dsi_bus->lanes) return ESP_ERR_INVALID_ARG;
    // The driver powers the panel up through the screen's MCU on the bus the board code opened (docs/WS10.md).
    if (!the_bus) { sim_trace("jd9365_error", "\"why\":\"I2C bus not open\""); return ESP_ERR_INVALID_STATE; }
    const uint8_t writes[][2] = {{0x95, 0x11}, {0x95, 0x17}, {0x96, 0x00}, {0x96, 0xFF}};
    for (const auto &w : writes) if (screen_mcu_write(w, 2) != ESP_OK) return ESP_FAIL;
    if (dpi->num_fbs < 1 || dpi->num_fbs > 3) return ESP_ERR_INVALID_ARG;
    auto *panel = new sim_lcd_panel{static_cast<int32_t>(t.h_size), static_cast<int32_t>(t.v_size), dpi->num_fbs, {}, false};
    for (int i = 0; i < panel->num_fbs; ++i) panel->fbs[i].assign(static_cast<size_t>(t.h_size) * t.v_size, 0);
    const double hz = dpi->dpi_clock_freq_mhz * 1e6 / total;
    the_panel = panel;
    *ret_panel = panel;
    // The end of each scan, in panel time.
    std::thread([panel, hz] {
        const int64_t period = static_cast<int64_t>(1e6 / hz);
        for (;;) {
            const int64_t deadline = sim_now_us() + period;
            next_scan_us = deadline;
            sim_sleep_until_us(deadline);
            esp_lcd_dpi_panel_frame_buf_complete_cb_t done;
            void *ctx;
            {
                std::lock_guard<std::mutex> hold(fb_lock);
                if (the_panel != panel) { next_scan_us = -1; return; }
                if (panel->next >= 0) { panel->shown = panel->next; panel->next = -1; }
                last_scan_us = sim_now_us();
                ++scans_total;
                done = panel->callbacks.on_frame_buf_complete;
                ctx = panel->callback_ctx;
            }
            if (done) done(panel, nullptr, ctx);
        }
    }).detach();
    return ESP_OK;
}

extern "C" esp_err_t esp_lcd_dpi_panel_get_frame_buffer(esp_lcd_panel_handle_t panel, uint32_t fb_num, void **fb0, ...) {
    if (!panel || fb_num < 1 || static_cast<int>(fb_num) > panel->num_fbs) return ESP_ERR_INVALID_ARG;
    *fb0 = panel->fbs[0].data();
    va_list more;
    va_start(more, fb0);
    for (uint32_t i = 1; i < fb_num; ++i) *va_arg(more, void **) = panel->fbs[i].data();
    va_end(more);
    return ESP_OK;
}

extern "C" esp_err_t esp_lcd_dpi_panel_register_event_callbacks(esp_lcd_panel_handle_t panel,
                                                                const esp_lcd_dpi_panel_event_callbacks_t *cbs, void *ctx) {
    if (!panel || !cbs) return ESP_ERR_INVALID_ARG;
    {
        std::lock_guard<std::mutex> hold(fb_lock);
        panel->callbacks = *cbs;
        panel->callback_ctx = ctx;
    }
    sim_trace("dpi_callbacks", "\"frame_buf_complete\":%s,\"fbs\":%d", cbs->on_frame_buf_complete ? "true" : "false",
              panel->num_fbs);
    std::lock_guard<std::mutex> hold(hw_lock);
    hw.avoid_tearing = cbs->on_frame_buf_complete && panel->num_fbs >= 2;
    return ESP_OK;
}

// A frame buffer handed over goes on the glass at the next end of scan; any other buffer is copied into the one shown.
extern "C" esp_err_t esp_lcd_panel_draw_bitmap(esp_lcd_panel_handle_t panel, int x1, int y1, int x2, int y2, const void *data) {
    if (!panel || !data || x1 >= x2 || y1 >= y2 || x1 < 0 || y1 < 0 || x2 > panel->w || y2 > panel->h) return ESP_ERR_INVALID_ARG;
    std::lock_guard<std::mutex> hold(fb_lock);
    const int index = panel->fb_index(data);
    if (index >= 0) {
        panel->next = index;
        sim_count("fb_swaps", 1);
        return ESP_OK;
    }
    const auto *src = static_cast<const uint16_t *>(data);
    for (int y = y1; y < y2; ++y)
        memcpy(&panel->fbs[panel->shown][static_cast<size_t>(y) * panel->w + x1], src + static_cast<size_t>(y - y1) * (x2 - x1),
               static_cast<size_t>(x2 - x1) * 2);
    sim_count("fb_copied_pixels", static_cast<int64_t>(x2 - x1) * (y2 - y1));
    return ESP_OK;
}
extern "C" esp_err_t esp_lcd_panel_reset(esp_lcd_panel_handle_t panel) { sim_trace("panel_reset", ""); return panel ? ESP_OK : ESP_ERR_INVALID_ARG; }
extern "C" esp_err_t esp_lcd_panel_init(esp_lcd_panel_handle_t panel) {
    if (!panel) return ESP_ERR_INVALID_ARG;
    panel->initialised = true;
    sim_trace("panel_init", "");
    return ESP_OK;
}
extern "C" esp_err_t esp_lcd_panel_disp_on_off(esp_lcd_panel_handle_t panel, bool on) {
    if (!panel || !panel->initialised) return ESP_ERR_INVALID_STATE;
    { std::lock_guard<std::mutex> hold(hw_lock); hw.panel_on = on; }
    sim_trace("panel_on", "\"on\":%s", on ? "true" : "false");
    return ESP_OK;
}
extern "C" esp_err_t esp_lcd_panel_disp_sleep(esp_lcd_panel_handle_t panel, bool sleep) {
    if (!panel) return ESP_ERR_INVALID_ARG;
    { std::lock_guard<std::mutex> hold(hw_lock); hw.panel_sleeping = sleep; }
    sim_trace("panel_sleep", "\"sleep\":%s", sleep ? "true" : "false");
    return ESP_OK;
}
extern "C" esp_err_t esp_lcd_panel_del(esp_lcd_panel_handle_t panel) { if (panel == the_panel) the_panel = nullptr; delete panel; return ESP_OK; }

extern "C" void axi_icm_ll_set_dw_gdma_qos_arbiter_prio(int port, int dir, uint32_t prio) {
    sim_trace("gdma_prio", "\"port\":%d,\"dir\":%d,\"prio\":%u", port, dir, prio);
    std::lock_guard<std::mutex> hold(hw_lock);
    if (port >= 0 && port < 2) hw.gdma_prio[port] = static_cast<int>(prio);
}

// ----------------------------------------------------------------------------------------------------------- touch
struct sim_touch { int address; esp_lcd_touch_config_t config; };
static sim_touch *the_touch = nullptr;

extern "C" esp_err_t esp_lcd_touch_new_i2c_gt911(esp_lcd_panel_io_handle_t io, const esp_lcd_touch_config_t *config,
                                                 esp_lcd_touch_handle_t *out) {
    if (!io || io->kind != 1) return ESP_ERR_INVALID_ARG;
    sim_count("i2c_reads", 1);  // the driver reads the product id
    if (io->address != touch_model_address() || sim_fault("touch_absent")) {
        sim_trace("gt911_probe", "\"addr\":%d,\"found\":false", io->address);
        ESP_LOGE("GT911", "touch_gt911_read_cfg(%d): GT911 read error!", __LINE__);
        return ESP_FAIL;
    }
    sim_trace("gt911_probe", "\"addr\":%d,\"found\":true,\"x_max\":%u,\"y_max\":%u,\"swap\":%d,\"mirror_x\":%d,"
              "\"mirror_y\":%d,\"rst\":%d,\"int\":%d", io->address, config->x_max, config->y_max, config->flags.swap_xy,
              config->flags.mirror_x, config->flags.mirror_y, config->rst_gpio_num, config->int_gpio_num);
    { std::lock_guard<std::mutex> hold(hw_lock); hw.touch_address = io->address; }
    the_touch = new sim_touch{io->address, *config};
    *out = the_touch;
    return ESP_OK;
}

extern "C" esp_err_t esp_lcd_touch_del(esp_lcd_touch_handle_t touch) {
    if (touch == the_touch) the_touch = nullptr;
    delete touch;
    return ESP_OK;
}

void sim_touch_set(const std::vector<std::pair<int, int>> &points) {
    std::lock_guard<std::mutex> hold(hw_lock);
    touch_points = points;
    touch_changed_at = sim_now_us();
    sim_trace("touch", "\"points\":%zu,\"x\":%d,\"y\":%d", points.size(), points.empty() ? -1 : points[0].first,
              points.empty() ? -1 : points[0].second);
}

static void touch_read(lv_indev_t *, lv_indev_data_t *data) {
    sim_count("touch_reads", 1);  // one I2C read of the GT9271 per poll
    std::lock_guard<std::mutex> hold(hw_lock);
    if (!the_touch || touch_points.empty()) { data->state = LV_INDEV_STATE_RELEASED; return; }
    if (the_touch->config.process_coordinates) {  // esp_lcd_touch hands the driver's whole read to this hook first
        uint16_t xs[5], ys[5], strength[5];
        uint8_t count = static_cast<uint8_t>(std::min<size_t>(touch_points.size(), 5));
        for (uint8_t i = 0; i < count; ++i) {
            xs[i] = static_cast<uint16_t>(touch_points[i].first);
            ys[i] = static_cast<uint16_t>(touch_points[i].second);
            strength[i] = 40;
        }
        the_touch->config.process_coordinates(the_touch, xs, ys, strength, &count, 5);
    }
    int x = touch_points[0].first, y = touch_points[0].second;
    const auto &flags = the_touch->config.flags;  // esp_lcd_touch applies these before LVGL sees the point
    if (flags.swap_xy) std::swap(x, y);
    if (flags.mirror_x) x = the_touch->config.x_max - 1 - x;
    if (flags.mirror_y) y = the_touch->config.y_max - 1 - y;
    data->point.x = std::clamp(x, 0, static_cast<int>(the_touch->config.x_max) - 1);
    data->point.y = std::clamp(y, 0, static_cast<int>(the_touch->config.y_max) - 1);
    data->state = LV_INDEV_STATE_PRESSED;
}

// ------------------------------------------------------------------------------------------------------ esp_lvgl_port
namespace {
std::recursive_timed_mutex lvgl_mutex;
lvgl_port_cfg_t port_cfg;
std::atomic<bool> port_started{false};

// Frame statistics: one entry per LVGL refresh that drew something. cpu_us is the LVGL task's own CPU time; LVGL's
// draw units run in threads of their own, so work_us (the whole process, everything else is idle while a frame
// draws) is the drawing work and wall_us the time from the start of the refresh to its last flush.
struct Frame { int64_t at_us, cpu_us, work_us, wall_us; int64_t pixels; int flushes; int64_t after_scan_us; int64_t instr; };
std::mutex stats_lock;
std::vector<Frame> frames;
std::vector<int64_t> touch_to_frame;
int64_t refr_instr_start = 0;
int64_t refr_cpu_start = 0, refr_start_us = 0, refr_work_start = 0, refr_wall_start = 0, refr_after_scan_us = -1;
uint64_t scans_at_reset = 0;
std::atomic<bool> in_refresh{false};  // between LVGL's REFR_START and REFR_READY
int64_t frame_pixels = 0;
int frame_flushes = 0;
uint64_t frames_total = 0;

int64_t thread_cpu_us() {
    timespec ts{};
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    return static_cast<int64_t>(ts.tv_sec) * 1000000 + ts.tv_nsec / 1000;
}

int64_t process_cpu_us() {
    timespec ts{};
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts);
    return static_cast<int64_t>(ts.tv_sec) * 1000000 + ts.tv_nsec / 1000;
}

int64_t steady_us() {
    return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

uint32_t tick_cb() { return static_cast<uint32_t>(sim_now_us() / 1000); }

void refr_event(lv_event_t *event);

// The frame statistics follow the first display the firmware creates (frame_pipe.c makes it).
void attach_stats() {
    static lv_display_t *attached = nullptr;
    lv_display_t *display = lv_display_get_default();
    if (!display || display == attached) return;
    attached = display;
    lv_display_add_event_cb(display, refr_event, LV_EVENT_REFR_START, nullptr);
    lv_display_add_event_cb(display, refr_event, LV_EVENT_REFR_READY, nullptr);
    const uint32_t px = display->buf_1 ? display->buf_1->data_size / 2 : 0;
    sim_trace("lvgl_display", "\"hres\":%d,\"vres\":%d,\"rotation\":%d,\"buffer_px\":%u,\"double\":%d,\"partial\":%d",
              static_cast<int>(display->hor_res), static_cast<int>(display->ver_res),
              static_cast<int>(lv_display_get_rotation(display)) * 90, px, display->buf_2 != nullptr,
              display->render_mode == LV_DISPLAY_RENDER_MODE_PARTIAL);
    std::lock_guard<std::mutex> hold(hw_lock);
    hw.double_buffer = display->buf_2 != nullptr;
    hw.draw_buffer_px = px;
}

// The panel-clock time the LVGL task sleeps until, -1 while it works: "settle" waits for it (sim_lvgl_settled).
std::atomic<int64_t> lvgl_sleeps_until{-1};

void lvgl_task(void *) {
    for (;;) {
        // With a stepped clock the scan and LVGL can wake at the same instant.
        // Deliver the due scan first, as the interrupt would on the board.
        // Otherwise idle_work sees the previous scan as late and skips strips.
        const int64_t tick = sim_now_us();
        while (next_scan_us >= 0 && next_scan_us <= tick)
            std::this_thread::sleep_for(std::chrono::microseconds(50));
        uint32_t wait_ms = 5;
        if (lvgl_mutex.try_lock_for(std::chrono::milliseconds(10))) {
            attach_stats();
            wait_ms = lv_timer_handler();
            lvgl_mutex.unlock();
        }
        wait_ms = std::clamp<uint32_t>(wait_ms, 1, static_cast<uint32_t>(port_cfg.task_max_sleep_ms));
        lvgl_sleeps_until = sim_now_us() + static_cast<int64_t>(wait_ms) * 1000;
        // The test may advance the frozen clock as soon as it sees the published deadline.
        // Sleeping a fresh relative interval here could leave both sides waiting forever.
        sim_sleep_until_us(lvgl_sleeps_until.load());
        lvgl_sleeps_until = -1;
    }
}

void refr_event(lv_event_t *event) {
    const lv_event_code_t code = lv_event_get_code(event);
    in_refresh = code == LV_EVENT_REFR_START;
    if (code == LV_EVENT_REFR_START) {
        refr_cpu_start = thread_cpu_us();
        refr_work_start = process_cpu_us();
        refr_instr_start = sim_instructions();
        refr_wall_start = steady_us();
        refr_start_us = sim_now_us();
        refr_after_scan_us = last_scan_us >= 0 ? refr_start_us - last_scan_us : -1;
        frame_pixels = 0;
        frame_flushes = 0;
        return;
    }
    if (code != LV_EVENT_REFR_READY || !frame_flushes) return;
    const int64_t now = sim_now_us();
    std::lock_guard<std::mutex> hold(stats_lock);
    frames.push_back({now, thread_cpu_us() - refr_cpu_start, process_cpu_us() - refr_work_start,
                      steady_us() - refr_wall_start, frame_pixels, frame_flushes, refr_after_scan_us,
                      sim_instructions() - refr_instr_start});
    if (frames.size() > 20000) frames.erase(frames.begin(), frames.begin() + 10000);
    ++frames_total;
    int64_t changed;
    { std::lock_guard<std::mutex> hw_hold(hw_lock); changed = touch_changed_at; touch_changed_at = -1; }
    if (changed >= 0) touch_to_frame.push_back(now - changed);
}

}  // namespace

// ------------------------------------------------------------------------------------------------------------- PPA
struct sim_ppa_client { ppa_client_config_t config; ppa_event_callbacks_t callbacks; };

extern "C" esp_err_t ppa_register_client(const ppa_client_config_t *config, ppa_client_handle_t *ret) {
    if (!config || !ret || config->oper_type != PPA_OPERATION_SRM) return ESP_ERR_INVALID_ARG;
    *ret = new sim_ppa_client{*config, {}};
    sim_trace("ppa_client", "\"pending\":%u", config->max_pending_trans_num);
    std::lock_guard<std::mutex> hold(hw_lock);
    hw.sw_rotate = true;  // turned by the PPA, outside LVGL
    return ESP_OK;
}

extern "C" esp_err_t ppa_unregister_client(ppa_client_handle_t client) {
    delete client;
    return ESP_OK;
}

extern "C" esp_err_t ppa_client_register_event_callbacks(ppa_client_handle_t client, const ppa_event_callbacks_t *cbs) {
    if (!client || !cbs) return ESP_ERR_INVALID_ARG;
    client->callbacks = *cbs;
    return ESP_OK;
}

// Checks as ESP-IDF's ppa_do_scale_rotate_mirror does (for RGB565 at scale 1), then turns or copies the block.
extern "C" esp_err_t ppa_do_scale_rotate_mirror(ppa_client_handle_t client, const ppa_srm_oper_config_t *op) {
    if (!client || !op || !op->in.buffer || !op->out.buffer) return ESP_ERR_INVALID_ARG;
    if (op->in.srm_cm != PPA_SRM_COLOR_MODE_RGB565 || op->out.srm_cm != PPA_SRM_COLOR_MODE_RGB565 || op->scale_x != 1.0f ||
        op->scale_y != 1.0f || op->mirror_x || op->mirror_y || op->rotation_angle > PPA_SRM_ROTATION_ANGLE_270) {
        sim_count("ppa_rejected", 1);
        return ESP_ERR_INVALID_ARG;
    }
    const uint32_t w = op->in.block_w, h = op->in.block_h;
    const bool turned = op->rotation_angle == PPA_SRM_ROTATION_ANGLE_90 || op->rotation_angle == PPA_SRM_ROTATION_ANGLE_270;
    const uint32_t out_w = turned ? h : w, out_h = turned ? w : h;
    if (!w || !h || op->in.block_offset_x + w > op->in.pic_w || op->in.block_offset_y + h > op->in.pic_h ||
        op->out.block_offset_x + out_w > op->out.pic_w || op->out.block_offset_y + out_h > op->out.pic_h ||
        static_cast<uint64_t>(op->out.pic_w) * op->out.pic_h * 2 > op->out.buffer_size) {
        sim_count("ppa_rejected", 1);
        sim_trace("ppa_rejected", "\"in\":[%u,%u,%u,%u,%u,%u],\"out\":[%u,%u,%u,%u]", op->in.pic_w, op->in.pic_h,
                  op->in.block_offset_x, op->in.block_offset_y, w, h, op->out.pic_w, op->out.pic_h,
                  op->out.block_offset_x, op->out.block_offset_y);
        return ESP_ERR_INVALID_ARG;
    }
    const auto *src = static_cast<const uint8_t *>(op->in.buffer) +
                      (static_cast<size_t>(op->in.block_offset_y) * op->in.pic_w + op->in.block_offset_x) * 2;
    auto *dst = static_cast<uint8_t *>(op->out.buffer) +
                (static_cast<size_t>(op->out.block_offset_y) * op->out.pic_w + op->out.block_offset_x) * 2;
    bool stripe;
    {
        std::lock_guard<std::mutex> hold(fb_lock);
        stripe = !the_panel || the_panel->fb_index(op->in.buffer) < 0;
        const int target = the_panel ? the_panel->fb_index(op->out.buffer) : -1;
        // With more than one frame buffer, the one being scanned must not change (the board would show it torn).
        if (target >= 0 && the_panel->num_fbs > 1 && target == the_panel->shown) sim_count("tear_writes", 1);
        if (op->rotation_angle == PPA_SRM_ROTATION_ANGLE_0) {
            for (uint32_t y = 0; y < h; ++y)
                memcpy(dst + static_cast<size_t>(y) * op->out.pic_w * 2, src + static_cast<size_t>(y) * op->in.pic_w * 2, w * 2);
        } else {
            // The PPA's angles have LVGL's rotation values (esp_lvgl_port and frame_pipe.c rely on it).
            lv_draw_sw_rotate(src, dst, static_cast<int32_t>(w), static_cast<int32_t>(h), static_cast<int32_t>(op->in.pic_w * 2),
                              static_cast<int32_t>(op->out.pic_w * 2), static_cast<lv_display_rotation_t>(op->rotation_angle),
                              LV_COLOR_FORMAT_RGB565);
        }
    }
    const int64_t pixels = static_cast<int64_t>(w) * h;
    if (stripe) {
        frame_pixels += pixels;
        ++frame_flushes;
        sim_count("flush_pixels", pixels);
    } else {
        sim_count("fb_sync_pixels", pixels);
        // Copied while a frame is being drawn: that frame waited for it (frame_pipe.c copies ahead when it can).
        if (in_refresh) sim_count("fb_sync_pixels_in_frame", pixels);
    }
    sim_count("ppa_ops", 1);
    if (client->callbacks.on_trans_done) client->callbacks.on_trans_done(client, nullptr, op->user_data);
    return ESP_OK;
}

// The PSRAM copy speed test is the board's own (display_bench.c is not built here).
extern "C" int bsp_display_bench_copy(char *json, size_t size) {return snprintf(json, size, "{}");}

// ----------------------------------------------------------------------------------------------- DMA2D 2D copy
struct async_memcpy_dma2d_t { async_memcpy_dma2d_config_t config; };

extern "C" esp_err_t esp_async_memcpy_install_dma2d(const async_memcpy_dma2d_config_t *config, async_memcpy_dma2d_handle_t *ret) {
    if (!config || !ret) return ESP_ERR_INVALID_ARG;
    *ret = new async_memcpy_dma2d_t{*config};
    return ESP_OK;
}

extern "C" esp_err_t esp_async_memcpy_uninstall_dma2d(async_memcpy_dma2d_handle_t mcp) {
    delete mcp;
    return ESP_OK;
}

static void dma2d_run(const async_memcpy_dma2d_trans_desc_t &t) {
    std::lock_guard<std::mutex> hold(fb_lock);
    const int target = the_panel ? the_panel->fb_index(t.dst_buffer) : -1;
    if (target >= 0 && the_panel->num_fbs > 1 && target == the_panel->shown) sim_count("tear_writes", 1);
    for (uint32_t y = 0; y < t.copy_height; ++y)
        memcpy(static_cast<uint8_t *>(t.dst_buffer) + ((static_cast<size_t>(t.dst_y) + y) * t.dst_stride + t.dst_x) * 2,
               static_cast<const uint8_t *>(t.src_buffer) + ((static_cast<size_t>(t.src_y) + y) * t.src_stride + t.src_x) * 2,
               static_cast<size_t>(t.copy_width) * 2);
}

// Checks the windows as ESP-IDF does, copies at once (2 bytes a pixel), then calls back as its interrupt would. With the
// fault "dma2d_late" the copy and its callback come 250 ms later, from another thread.
extern "C" esp_err_t esp_async_memcpy_dma2d(async_memcpy_dma2d_handle_t mcp, const async_memcpy_dma2d_trans_desc_t *t,
                                            async_memcpy_dma2d_isr_cb_t cb, void *args) {
    if (!mcp || !t || !t->src_buffer || !t->dst_buffer || t->pixel_format != ESP_COLOR_FOURCC_RGB16 || !t->copy_width ||
        !t->copy_height || t->src_x + t->copy_width > t->src_stride || t->src_y + t->copy_height > t->src_height ||
        t->dst_x + t->copy_width > t->dst_stride || t->dst_y + t->copy_height > t->dst_height) {
        sim_count("dma2d_rejected", 1);
        return ESP_ERR_INVALID_ARG;
    }
    const bool late = sim_fault("dma2d_late");
    if (!late) dma2d_run(*t);
    const int64_t pixels = static_cast<int64_t>(t->copy_width) * t->copy_height;
    sim_count("dma2d_copies", 1);
    sim_count("dma2d_pixels", pixels);
    bool from_fb;
    {
        std::lock_guard<std::mutex> hold(fb_lock);
        from_fb = the_panel && the_panel->fb_index(t->src_buffer) >= 0;
    }
    lv_display_t *disp = lv_display_get_default();
    const bool stripe = disp && ((disp->buf_1 && t->src_buffer == disp->buf_1->data) ||
                                 (disp->buf_2 && t->src_buffer == disp->buf_2->data));
    if (from_fb) {  // the back buffer brought up to date from the front one, as by the PPA
        sim_count("fb_sync_pixels", pixels);
        if (in_refresh) sim_count("fb_sync_pixels_in_frame", pixels);
    } else if (stripe) {
        frame_pixels += pixels;
        ++frame_flushes;
        sim_count("flush_pixels", pixels);
    } else {
        sim_count("dma2d_picture_copies", 1);  // a swipe frame put together from pictures (frame_pipe.c, the glide)
    }
    if (late) {
        std::thread([mcp, copy = *t, cb, args] {
            sim_sleep_us(250000);
            dma2d_run(copy);
            if (cb) cb(mcp, nullptr, args);
        }).detach();
    } else if (cb) {
        cb(mcp, nullptr, args);
    }
    return ESP_OK;
}

extern "C" esp_err_t lvgl_port_init(const lvgl_port_cfg_t *cfg) {
    if (port_started.exchange(true)) return ESP_ERR_INVALID_STATE;
    port_cfg = *cfg;
    lv_init();
    lv_tick_set_cb(tick_cb);
    sim_trace("lvgl_port", "\"prio\":%d,\"stack\":%d,\"core\":%d,\"psram_stack\":%d,\"max_sleep\":%d", cfg->task_priority,
              cfg->task_stack, cfg->task_affinity, (cfg->task_stack_caps & (1 << 10)) != 0, cfg->task_max_sleep_ms);
    return xTaskCreatePinnedToCore(lvgl_task, "taskLVGL", static_cast<uint32_t>(cfg->task_stack), nullptr,
                                   static_cast<UBaseType_t>(cfg->task_priority), nullptr, cfg->task_affinity) == pdPASS
               ? ESP_OK : ESP_FAIL;
}

extern "C" bool lvgl_port_lock(uint32_t timeout_ms) {
    if (!timeout_ms) { lvgl_mutex.lock(); return true; }
    return lvgl_mutex.try_lock_for(std::chrono::milliseconds(timeout_ms));
}
extern "C" void lvgl_port_unlock(void) { lvgl_mutex.unlock(); }

extern "C" lv_indev_t *lvgl_port_add_touch(const lvgl_port_touch_cfg_t *cfg) {
    if (!cfg->handle) return nullptr;
    std::lock_guard<std::recursive_timed_mutex> hold(lvgl_mutex);
    lv_indev_t *indev = lv_indev_create();
    lv_indev_set_type(indev, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(indev, touch_read);
    lv_indev_set_display(indev, cfg->disp);
    sim_trace("lvgl_touch", "");
    return indev;
}

// ------------------------------------------------------------------------------------------------- control helpers
bool sim_screenshot(const std::string &path) {
    if (!the_panel) return false;
    std::lock_guard<std::recursive_timed_mutex> lvgl(lvgl_mutex);  // no half-flushed frame
    std::lock_guard<std::mutex> hold(fb_lock);
    FILE *file = fopen(path.c_str(), "wb");
    if (!file) return false;
    const auto &fb = the_panel->fbs[the_panel->next >= 0 ? the_panel->next : the_panel->shown];
    const bool ok = fwrite(fb.data(), 2, fb.size(), file) == fb.size();
    return fclose(file) == 0 && ok;
}

void sim_frame_stats_reset() {
    std::lock_guard<std::mutex> hold(stats_lock);
    frames.clear();
    touch_to_frame.clear();
    scans_at_reset = scans_total;
}

static int64_t percentile(std::vector<int64_t> values, double p) {
    if (values.empty()) return 0;
    std::sort(values.begin(), values.end());
    return values[std::min(values.size() - 1, static_cast<size_t>(p * (values.size() - 1) + 0.5))];
}

std::string sim_frame_stats_json(bool reset) {
    std::lock_guard<std::mutex> hold(stats_lock);
    std::vector<int64_t> cpu, work, wall, pixels, gaps, after_scan, instr;
    int64_t instr_total = 0;
    int64_t flushes = 0;
    for (size_t i = 0; i < frames.size(); ++i) {
        if (frames[i].after_scan_us >= 0) after_scan.push_back(frames[i].after_scan_us);
        cpu.push_back(frames[i].cpu_us);
        instr.push_back(frames[i].instr);
        instr_total += frames[i].instr;
        work.push_back(frames[i].work_us);
        wall.push_back(frames[i].wall_us);
        pixels.push_back(frames[i].pixels);
        flushes += frames[i].flushes;
        if (i) gaps.push_back(frames[i].at_us - frames[i - 1].at_us);
    }
    const double span = frames.size() > 1 ? (frames.back().at_us - frames.front().at_us) / 1e6 : 0;
    int64_t pixel_total = 0;
    for (auto p : pixels) pixel_total += p;
    char text[1600];
    snprintf(text, sizeof(text),
             "{\"frames\":%zu,\"frames_total\":%llu,\"span_s\":%.3f,\"fps\":%.2f,\"cpu_us\":{\"p50\":%lld,\"p95\":%lld,"
             "\"max\":%lld},\"work_us\":{\"p50\":%lld,\"p95\":%lld},\"wall_us\":{\"p50\":%lld,\"p95\":%lld},"
             "\"pixels\":{\"total\":%lld,\"p50\":%lld,\"max\":%lld},\"flushes\":%lld,"
             "\"frame_gap_us\":{\"p50\":%lld,\"p95\":%lld,\"max\":%lld},\"touch_to_frame_us\":{\"n\":%zu,\"p50\":%lld,"
             "\"p95\":%lld,\"max\":%lld},\"scans\":%llu,\"start_after_scan_us\":{\"p50\":%lld,\"p95\":%lld,\"max\":%lld},"
             "\"instr\":{\"p50\":%lld,\"p95\":%lld,\"max\":%lld,\"total\":%lld}}",
             frames.size(), static_cast<unsigned long long>(frames_total), span,
             span > 0 ? (frames.size() - 1) / span : 0.0, static_cast<long long>(percentile(cpu, 0.5)),
             static_cast<long long>(percentile(cpu, 0.95)), static_cast<long long>(percentile(cpu, 1.0)),
             static_cast<long long>(percentile(work, 0.5)), static_cast<long long>(percentile(work, 0.95)),
             static_cast<long long>(percentile(wall, 0.5)), static_cast<long long>(percentile(wall, 0.95)),
             static_cast<long long>(pixel_total), static_cast<long long>(percentile(pixels, 0.5)),
             static_cast<long long>(percentile(pixels, 1.0)), static_cast<long long>(flushes),
             static_cast<long long>(percentile(gaps, 0.5)), static_cast<long long>(percentile(gaps, 0.95)),
             static_cast<long long>(percentile(gaps, 1.0)), touch_to_frame.size(),
             static_cast<long long>(percentile(touch_to_frame, 0.5)), static_cast<long long>(percentile(touch_to_frame, 0.95)),
             static_cast<long long>(percentile(touch_to_frame, 1.0)),
             static_cast<unsigned long long>(scans_total - scans_at_reset),
             static_cast<long long>(percentile(after_scan, 0.5)), static_cast<long long>(percentile(after_scan, 0.95)),
             static_cast<long long>(percentile(after_scan, 1.0)), static_cast<long long>(percentile(instr, 0.5)),
             static_cast<long long>(percentile(instr, 0.95)), static_cast<long long>(percentile(instr, 1.0)),
             static_cast<long long>(instr_total));
    if (reset) { frames.clear(); touch_to_frame.clear(); scans_at_reset = scans_total; }
    return text;
}

std::string sim_ui_text() {
    std::vector<char> buffer(8192, 0);
    int result = -1;  // ui_debug_visible_text: 0 when it fitted
    if (lvgl_mutex.try_lock_for(std::chrono::milliseconds(500))) {
        result = ui_debug_visible_text(buffer.data(), buffer.size());
        lvgl_mutex.unlock();
    }
    std::string out = "{\"result\":" + std::to_string(result) + ",\"text\":\"";
    for (const char *c = buffer.data(); *c; ++c) {
        if (*c == '"' || *c == '\\') { out += '\\'; out += *c; }
        else if (static_cast<unsigned char>(*c) < 0x20) { char esc[8]; snprintf(esc, sizeof(esc), "\\u%04x", *c); out += esc; }
        else out += *c;
    }
    return out + "\"}";
}

// Every object on the active screen and the top layers, in drawing order: what an agent needs to find "the key that says
// Build" without hard-coding pixels. Coordinates are the UI's landscape ones (what tap() takes).
static void ui_tree_add(cJSON *list, lv_obj_t *obj, int parent, int depth, bool all) {
    const bool visible = lv_obj_is_visible(obj);
    if (!all && !visible) return;
    lv_area_t a;
    lv_obj_get_coords(obj, &a);
    cJSON *item = cJSON_CreateObject();
    const lv_obj_class_t *cls = lv_obj_get_class(obj);
    cJSON_AddStringToObject(item, "type", cls && cls->name ? cls->name : "obj");
    cJSON_AddNumberToObject(item, "parent", parent);
    cJSON_AddNumberToObject(item, "depth", depth);
    cJSON *box = cJSON_AddArrayToObject(item, "box");
    for (int32_t v : {a.x1, a.y1, a.x2, a.y2}) cJSON_AddItemToArray(box, cJSON_CreateNumber(v));
    if (lv_obj_check_type(obj, &lv_label_class)) cJSON_AddStringToObject(item, "text", lv_label_get_text(obj));
#if LV_USE_SLIDER
    if (lv_obj_check_type(obj, &lv_slider_class)) cJSON_AddNumberToObject(item, "value", lv_slider_get_value(obj));
#endif
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"  // its replacements are generated per flag
    if (lv_obj_has_flag(obj, LV_OBJ_FLAG_CLICKABLE)) cJSON_AddTrueToObject(item, "clickable");
#pragma GCC diagnostic pop
    if (!visible) cJSON_AddTrueToObject(item, "hidden");
    const lv_state_t state = lv_obj_get_state(obj);
    if (state & LV_STATE_CHECKED) cJSON_AddTrueToObject(item, "checked");
    if (state & LV_STATE_PRESSED) cJSON_AddTrueToObject(item, "pressed");
    if (state & LV_STATE_DISABLED) cJSON_AddTrueToObject(item, "disabled");
    const lv_opa_t opa = lv_obj_get_style_opa_recursive(obj, LV_PART_MAIN);
    if (opa < LV_OPA_COVER) cJSON_AddNumberToObject(item, "opa", opa);
    const int index = cJSON_GetArraySize(list);
    cJSON_AddItemToArray(list, item);
    const uint32_t children = lv_obj_get_child_count(obj);
    for (uint32_t i = 0; i < children; ++i) ui_tree_add(list, lv_obj_get_child(obj, static_cast<int32_t>(i)), index, depth + 1, all);
}

std::string sim_ui_tree(bool all) {
    if (!lvgl_mutex.try_lock_for(std::chrono::milliseconds(500))) return "null";
    cJSON *list = cJSON_CreateArray();
    lv_display_t *display = lv_display_get_default();
    if (display) {
        ui_tree_add(list, lv_display_get_screen_active(display), -1, 0, all);
        ui_tree_add(list, lv_display_get_layer_top(display), -1, 0, all);
        ui_tree_add(list, lv_display_get_layer_sys(display), -1, 0, all);
    }
    lvgl_mutex.unlock();
    char *text = cJSON_PrintUnformatted(list);
    std::string out = text ? text : "null";
    cJSON_free(text);
    cJSON_Delete(list);
    return out;
}

bool sim_lvgl_settled(int timeout_ms) {
    const int64_t give_up = steady_us() + static_cast<int64_t>(timeout_ms) * 1000;
    while (steady_us() < give_up) {
        const int64_t until = lvgl_sleeps_until;
        // Both threads wake on a clock step. Let the scan callback finish
        // handing over its buffer before the test advances time again.
        const int64_t now = sim_now_us();
        if (until > now && next_scan_us > now) return true;
        std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
    return false;
}

void sim_hw_init() {}

// The active screen redrawn whole `count` times in a row, as FQ_BENCH's "draw" does (frame buffers left alone): instructions per redraw (all threads, see
// sim_instructions) and the time on this PC. A steady number to compare drawing changes with.
std::string sim_redraw_bench(int count) {
    if (!lvgl_mutex.try_lock_for(std::chrono::milliseconds(2000))) return "null";
    std::vector<int64_t> instr, wall, work;
    // Dry runs bypass the DMA stats. Count the actual areas LVGL submitted.
    struct Counts { int64_t pixels = 0, flushes = 0; } counts;
    auto count_flush = [](lv_event_t *event) {
        auto *out = static_cast<Counts *>(lv_event_get_user_data(event));
        out->pixels += lv_area_get_size(static_cast<const lv_area_t *>(lv_event_get_param(event)));
        ++out->flushes;
    };
    auto *display = lv_display_get_default();
    lv_display_add_event_cb(display, count_flush, LV_EVENT_FLUSH_START, &counts);
    bsp_display_set_dry_run(true);  // drawing only (as FQ_BENCH "draw"): no waiting for a scan, which a frozen clock never ends
    for (int i = 0; i < count; ++i) {
        lv_obj_invalidate(lv_screen_active());
        const int64_t start_instr = sim_instructions(), start_wall = steady_us(), start_work = process_cpu_us();
        lv_refr_now(nullptr);
        work.push_back(process_cpu_us() - start_work);
        instr.push_back(sim_instructions() - start_instr);
        wall.push_back(steady_us() - start_wall);
    }
    bsp_display_set_dry_run(false);
    lv_display_remove_event_cb_with_user_data(display, count_flush, &counts);
    lvgl_mutex.unlock();
    char text[384];
    snprintf(text, sizeof(text), "{\"instr\":{\"min\":%lld,\"p50\":%lld,\"max\":%lld},\"wall_us\":{\"min\":%lld,\"p50\":%lld},"
             "\"work_us\":{\"min\":%lld,\"p50\":%lld},\"total_px\":%lld,\"total_flushes\":%lld}",
             static_cast<long long>(percentile(instr, 0.0)), static_cast<long long>(percentile(instr, 0.5)),
             static_cast<long long>(percentile(instr, 1.0)), static_cast<long long>(percentile(wall, 0.0)),
             static_cast<long long>(percentile(wall, 0.5)), static_cast<long long>(percentile(work, 0.0)),
             static_cast<long long>(percentile(work, 0.5)), static_cast<long long>(counts.pixels),
             static_cast<long long>(counts.flushes));
    return text;
}

// FQ_BENCH's PPA, DMA and CPU copy timings (display_bench.c) mean nothing on a PC: the board's memory is the question.
extern "C" esp_err_t bsp_display_bench_memory(char *json, size_t size)
{
    snprintf(json, size, "{\"hardware\":false}");
    return ESP_ERR_NOT_SUPPORTED;
}

// FQ_PROF samples the board's program counters; the virtual panel has callgrind for that (tools/vp_perf.py).
extern "C" bool bsp_prof_start(void) { return false; }
extern "C" void bsp_prof_stop(void) {}
extern "C" int bsp_prof_samples(int, const uint32_t **pcs) { *pcs = nullptr; return 0; }
extern "C" void bsp_tl_rec(const char *, int) {}
extern "C" void bsp_tl_val(const char *, uint32_t) {}
extern "C" bool bsp_tl_start(void) { return false; }
extern "C" void bsp_tl_stop(void) {}
extern "C" int bsp_tl_events(const uint32_t **words) { *words = nullptr; return 0; }
