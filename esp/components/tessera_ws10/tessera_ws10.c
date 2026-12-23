/*
 * Tessera board support: Waveshare ESP32-P4-WIFI6-DB + Waveshare 10.1-DSI-TOUCH-A.
 *
 * Pins, timing and the backlight come from Waveshare's ESP32-P4-WIFI6-DB BSP and the board schematic (docs/WS10.md).
 * NOT YET RUN ON THE HARDWARE: the list of things to check is in docs/WS10.md.
 */
#include "bsp/esp-bsp.h"
#include <stdio.h>
#include "esp_attr.h"

#include "sdkconfig.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_panel_ops.h"
#include "esp_ldo_regulator.h"
#include "esp_lcd_jd9365.h"
#include "esp_lcd_touch_gt911.h"
#include "hal/axi_icm_ll.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "frame_pipe.h"
#include "esp_lvgl_port.h"
#include "turned_draw.h"

static const char *TAG = "ws10";

/* MIPI DSI: 2 lanes at 1500 Mbit/s, Waveshare's rate for this screen. The D-PHY runs from LDO3 at 2.5 V. */
#define DSI_LANES               (2)
#define DSI_LANE_MBPS           (1500)
#define DSI_PHY_LDO_CHANNEL     (3)
#define DSI_PHY_LDO_MV          (2500)
/* The screen's MCU: panel power (0x95) and backlight (0x96, 0 to 255). */
#define SCREEN_MCU_ADDRESS      (0x45)
#define BACKLIGHT_REGISTER      (0x96)
#define I2C_SPEED_HZ            (400000)
/* Vertical front porch for 60 Hz at Waveshare's 80 MHz pixel clock: 1280 + 4 + 10 + 221 = 1515 lines a frame. */
#define PANEL_60HZ_VFP          (221)

static i2c_master_bus_handle_t s_i2c;
static i2c_master_dev_handle_t s_backlight;
static esp_ldo_channel_handle_t s_phy_ldo;
static esp_lcd_panel_handle_t s_panel;
static lv_indev_t *s_touch;
static float s_refresh_hz;
static int s_rotation = CONFIG_TESSERA_DISPLAY_ROTATION == 270 ? 270 : 90;
static bool s_panel_on = false;
static int s_backlight_raw = -1;

/* Non-blocking smooth backlight fade state (~24 bytes in BSS, driven on Core 1 by bsp_display_brightness_tick). */
static struct {
    bool active;
    uint8_t start_raw;
    uint8_t target_raw;
    uint32_t duration_ms;
    int64_t start_us;
    int64_t last_step_us;
} s_fade;

#define FADE_STEP_INTERVAL_US (16000LL) /* ~60 steps/s over I2C */

esp_err_t bsp_i2c_init(void)
{
    if (s_i2c) {
        return ESP_OK;
    }
    const i2c_master_bus_config_t config = {
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .i2c_port = BSP_I2C_NUM,
        .sda_io_num = BSP_I2C_SDA,
        .scl_io_num = BSP_I2C_SCL,
        .glitch_ignore_cnt = 7,
        /* The DSI connector has 2.2 k pull-ups on the screen side. */
    };
    return i2c_new_master_bus(&config, &s_i2c);
}

i2c_master_bus_handle_t bsp_i2c_get_handle(void)
{
    return s_i2c;
}

/* Not the abort macros anywhere here: a screen or touch chip that does not answer must not restart the panel in a
 * loop before the host link runs, which is the only way to put new firmware on it. */
static esp_err_t backlight_init(void)
{
    if (s_backlight) {
        return ESP_OK;
    }
    ESP_RETURN_ON_ERROR(bsp_i2c_init(), TAG, "I2C bus not opened");
    const i2c_device_config_t config = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = SCREEN_MCU_ADDRESS,
        .scl_speed_hz = I2C_SPEED_HZ,
    };
    return i2c_master_bus_add_device(s_i2c, &config, &s_backlight);
}

static esp_err_t backlight_write_raw(uint8_t raw)
{
    ESP_RETURN_ON_ERROR(backlight_init(), TAG, "Backlight controller not ready");
    const uint8_t data[2] = {BACKLIGHT_REGISTER, raw};
    const esp_err_t err = i2c_master_transmit(s_backlight, data, sizeof(data), 100);
    if (err == ESP_OK) {
        s_backlight_raw = raw;
    }
    return err;
}

esp_err_t bsp_display_set_panel_on(bool on)
{
    if (s_panel_on == on) {
        return ESP_OK;
    }
    if (!s_panel) {
        s_panel_on = on;
        return ESP_OK;
    }
    const esp_err_t err = esp_lcd_panel_disp_on_off(s_panel, on);
    if (err == ESP_OK) {
        s_panel_on = on;
        ESP_LOGI(TAG, "Panel display %s", on ? "on" : "sleep");
    } else {
        ESP_LOGW(TAG, "Panel display %s failed: %s", on ? "on" : "sleep", esp_err_to_name(err));
    }
    return err;
}

bool bsp_display_is_panel_on(void)
{
    return s_panel_on;
}

esp_err_t bsp_display_brightness_set(int brightness_percent)
{
    if (brightness_percent > 100) {
        brightness_percent = 100;
    }
    if (brightness_percent < 0) {
        brightness_percent = 0;
    }
    s_fade.active = false;
    const uint8_t raw = bsp_brightness_gamma(brightness_percent);
    if (raw > 0 && !s_panel_on) {
        (void)bsp_display_set_panel_on(true);
    }
    ESP_LOGI(TAG, "Backlight %d%% (raw %u)", brightness_percent, (unsigned)raw);
    return backlight_write_raw(raw);
}

esp_err_t bsp_display_brightness_fade(int target_percent, uint32_t duration_ms)
{
    if (target_percent > 100) {
        target_percent = 100;
    }
    if (target_percent < 0) {
        target_percent = 0;
    }
    const uint8_t target_raw = bsp_brightness_gamma(target_percent);
    if (target_raw > 0 && !s_panel_on) {
        (void)bsp_display_set_panel_on(true);
    }
    ESP_RETURN_ON_ERROR(backlight_init(), TAG, "Backlight controller not ready");
    if (duration_ms == 0 || s_backlight_raw < 0 || s_backlight_raw == target_raw) {
        s_fade.active = false;
        ESP_LOGI(TAG, "Backlight %d%% (raw %u)", target_percent, (unsigned)target_raw);
        return backlight_write_raw(target_raw);
    }
    const int64_t now = esp_timer_get_time();
    s_fade.start_raw = (uint8_t)s_backlight_raw;
    s_fade.target_raw = target_raw;
    s_fade.duration_ms = duration_ms;
    s_fade.start_us = now;
    s_fade.last_step_us = now;
    s_fade.active = true;
    ESP_LOGI(TAG, "Backlight fade -> %d%% (raw %u -> %u over %u ms)", target_percent, (unsigned)s_fade.start_raw,
             (unsigned)target_raw, (unsigned)duration_ms);
    return ESP_OK;
}

void bsp_display_brightness_tick(int64_t now_us)
{
    if (!s_fade.active) {
        return;
    }
    const int64_t elapsed_us = now_us > s_fade.start_us ? now_us - s_fade.start_us : 0;
    const uint32_t elapsed_ms = (uint32_t)(elapsed_us / 1000LL);
    const bool done = elapsed_ms >= s_fade.duration_ms;
    if (!done && (now_us - s_fade.last_step_us) < FADE_STEP_INTERVAL_US) {
        return;
    }
    s_fade.last_step_us = now_us;
    const uint8_t next = bsp_brightness_fade_step(s_fade.start_raw, s_fade.target_raw, elapsed_ms, s_fade.duration_ms);
    if ((int)next != s_backlight_raw) {
        (void)backlight_write_raw(next);
    }
    if (done) {
        s_fade.active = false;
    }
}

bool bsp_display_brightness_fading(void)
{
    return s_fade.active;
}

static esp_err_t screen_new(esp_lcd_panel_io_handle_t *ret_io, esp_lcd_panel_handle_t *ret_panel)
{
    esp_err_t ret = ESP_OK;
    esp_lcd_dsi_bus_handle_t bus = NULL;
    esp_lcd_panel_io_handle_t io = NULL;
    esp_lcd_panel_handle_t panel = NULL;

    const esp_ldo_channel_config_t ldo = {.chan_id = DSI_PHY_LDO_CHANNEL, .voltage_mv = DSI_PHY_LDO_MV};
    ESP_RETURN_ON_ERROR(esp_ldo_acquire_channel(&ldo, &s_phy_ldo), TAG, "DSI PHY power (LDO3) not on");

    /* phy_clk_src left at 0: IDF picks the right source for the v3.x chip. */
    const esp_lcd_dsi_bus_config_t bus_config = {
        .bus_id = 0,
        .num_data_lanes = DSI_LANES,
        .lane_bit_rate_mbps = DSI_LANE_MBPS,
    };
    ESP_GOTO_ON_ERROR(esp_lcd_new_dsi_bus(&bus_config, &bus), err, TAG, "DSI bus not created");

    const esp_lcd_dbi_io_config_t dbi_config = {.virtual_channel = 0, .lcd_cmd_bits = 8, .lcd_param_bits = 8};
    ESP_GOTO_ON_ERROR(esp_lcd_new_panel_io_dbi(bus, &dbi_config, &io), err, TAG, "DSI command channel not created");

    /* Waveshare's 800 x 1280 timing: 80 MHz, 60 Hz. The driver's own init table is the one Waveshare uses for this
     * screen. The driver powers the panel up through the screen's MCU (I2C port 1, GPIO7/8, 0x45) and reuses the bus
     * opened here, so the bus must be open first. It also turns DMA2D on itself. */
    ESP_GOTO_ON_ERROR(bsp_i2c_init(), err, TAG, "I2C bus not opened");
    esp_lcd_dpi_panel_config_t dpi_config = JD9365_800_1280_PANEL_60HZ_DPI_CONFIG(LCD_COLOR_FMT_RGB565);
    dpi_config.num_fbs = 2;  /* one on the glass, one being drawn; they swap at the end of a scan (frame_pipe.c) */
#if !CONFIG_TESSERA_PANEL_WAVESHARE_TIMING
    /* Despite its name that timing scans at 80 MHz / (880 x 1324) = 68.66 Hz. A longer vertical front porch makes it
     * 80 MHz / (880 x 1515) = 60.01 Hz (Kconfig: Tessera > Panel refresh). */
    dpi_config.video_timing.vsync_front_porch = PANEL_60HZ_VFP;
#endif
    s_refresh_hz = dpi_config.dpi_clock_freq_mhz * 1e6f /
                   ((float)(dpi_config.video_timing.h_size + dpi_config.video_timing.hsync_pulse_width +
                            dpi_config.video_timing.hsync_back_porch + dpi_config.video_timing.hsync_front_porch) *
                    (float)(dpi_config.video_timing.v_size + dpi_config.video_timing.vsync_pulse_width +
                            dpi_config.video_timing.vsync_back_porch + dpi_config.video_timing.vsync_front_porch));
    ESP_LOGI(TAG, "Panel refresh %.2f Hz", (double)s_refresh_hz);
    jd9365_vendor_config_t vendor_config = {
        .mipi_config = {
            .dsi_bus = bus,
            .dpi_config = &dpi_config,
            .lane_num = DSI_LANES,
        },
    };
    const esp_lcd_panel_dev_config_t panel_config = {
        .bits_per_pixel = 16,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .reset_gpio_num = GPIO_NUM_NC,  /* no reset line on the connector */
        .vendor_config = &vendor_config,
    };
    ESP_GOTO_ON_ERROR(esp_lcd_new_panel_jd9365(io, &panel_config, &panel), err, TAG, "JD9365 panel not created");
    ESP_GOTO_ON_ERROR(esp_lcd_panel_reset(panel), err, TAG, "Panel reset failed");
    ESP_GOTO_ON_ERROR(esp_lcd_panel_init(panel), err, TAG, "Panel init failed");
    ESP_GOTO_ON_ERROR(esp_lcd_panel_disp_on_off(panel, true), err, TAG, "Panel on failed");
    s_panel = panel;
    s_panel_on = true;

    /* 1280 x 800 at 60 Hz in RGB565 reads about 120 MB/s from PSRAM. Highest read priority for the panel's DW-GDMA
     * ports, so CPU use of PSRAM cannot leave a line without data. */
    axi_icm_ll_set_dw_gdma_qos_arbiter_prio(0, 0, 15);
    axi_icm_ll_set_dw_gdma_qos_arbiter_prio(1, 0, 15);

    /* The driver leaves the backlight at full; dark until the application lights it after the first frame. */
    if (bsp_display_brightness_set(0) != ESP_OK) {
        ESP_LOGW(TAG, "Backlight did not answer");
    }
    *ret_io = io;
    *ret_panel = panel;
    return ESP_OK;

err:
    if (panel) {
        esp_lcd_panel_del(panel);
    }
    if (io) {
        esp_lcd_panel_io_del(io);
    }
    if (bus) {
        esp_lcd_del_dsi_bus(bus);
    }
    esp_ldo_release_channel(s_phy_ldo);
    s_phy_ldo = NULL;
    return ret;
}

/* Every touch read passes here with all the points the GT9271 reports (up to CONFIG_ESP_LCD_TOUCH_MAX_POINTS). A read
 * with no finger does not, so a gap longer than a few polls (the touch is read once a frame) starts a new touch. */
static volatile int s_peak_fingers, s_fingers_now;
static int64_t s_fingers_at_us;
static void note_fingers(esp_lcd_touch_handle_t tp, uint16_t *x, uint16_t *y, uint16_t *strength, uint8_t *point_num,
                         uint8_t max_point_num)
{
    (void)tp; (void)x; (void)y; (void)strength; (void)max_point_num;
    const int64_t now = esp_timer_get_time();
    const int fingers = *point_num;
    s_peak_fingers = now - s_fingers_at_us > 60000 || fingers > s_peak_fingers ? fingers : s_peak_fingers;
    s_fingers_now = fingers;
    s_fingers_at_us = now;
}

int bsp_touch_fingers_now(void)
{
    return s_fingers_now;
}

int bsp_touch_peak_fingers(void)
{
    return s_peak_fingers;
}

/* Touch played back by the panel itself (FQ_SWIPE): speed tests of swipes and taps with nobody at the glass. While a
 * gesture plays, it replaces what the touch chip reports. Landscape points, turned back to the panel's own (LVGL turns
 * every point it reads, lv_display_rotate_point). */
static struct {
    volatile bool on;
    int64_t start_us;
    int32_t x0, y0, x1, y1;
    uint32_t move_ms, hold_ms;
    lv_indev_read_cb_t chip_read;
} s_inject;

static void touch_read(lv_indev_t *indev, lv_indev_data_t *data)
{
    if (s_inject.chip_read) {
        s_inject.chip_read(indev, data);
    }
    if (!s_inject.on) {
        return;
    }
    const int64_t ms = (esp_timer_get_time() - s_inject.start_us) / 1000;
    if (ms >= (int64_t)(s_inject.move_ms + s_inject.hold_ms)) {
        s_inject.on = false;
        data->state = LV_INDEV_STATE_RELEASED;
        return;
    }
    const int64_t done = ms < (int64_t)s_inject.move_ms ? ms : (int64_t)s_inject.move_ms;
    const int32_t span = s_inject.move_ms ? (int32_t)s_inject.move_ms : 1;
    const int32_t x = s_inject.x0 + (int32_t)((s_inject.x1 - s_inject.x0) * done / span);
    const int32_t y = s_inject.y0 + (int32_t)((s_inject.y1 - s_inject.y0) * done / span);
    /* The inverse of lv_display_rotate_point for the landscape turn. */
    if (s_rotation == 270) {
        data->point.x = BSP_LCD_H_RES - 1 - y;
        data->point.y = x;
    } else {
        data->point.x = y;
        data->point.y = BSP_LCD_V_RES - 1 - x;
    }
    data->state = LV_INDEV_STATE_PRESSED;
    s_fingers_now = 1;
    s_peak_fingers = 1;
    s_fingers_at_us = esp_timer_get_time();
}

bool bsp_touch_inject(int32_t x0, int32_t y0, int32_t x1, int32_t y1, uint32_t move_ms, uint32_t hold_ms)
{
    if (!s_touch || !s_inject.chip_read || x0 < 0 || y0 < 0 || x1 < 0 || y1 < 0 || x0 >= BSP_SCREEN_W ||
        x1 >= BSP_SCREEN_W || y0 >= BSP_SCREEN_H || y1 >= BSP_SCREEN_H || move_ms > 10000 || hold_ms > 10000) {
        return false;
    }
    s_inject.on = false;
    s_inject.x0 = x0;
    s_inject.y0 = y0;
    s_inject.x1 = x1;
    s_inject.y1 = y1;
    s_inject.move_ms = move_ms;
    s_inject.hold_ms = hold_ms;
    s_inject.start_us = esp_timer_get_time();
    s_inject.on = true;
    return true;
}

static lv_indev_t *touch_start(lv_display_t *display)
{
    const esp_lcd_touch_config_t config = {
        /* The panel's own orientation: LVGL turns the points with the display. */
        .x_max = BSP_LCD_H_RES,
        .y_max = BSP_LCD_V_RES,
        .rst_gpio_num = GPIO_NUM_NC,
        .int_gpio_num = GPIO_NUM_NC,  /* polled */
        .process_coordinates = note_fingers,
    };
    esp_lcd_panel_io_i2c_config_t io_config = ESP_LCD_TOUCH_IO_I2C_GT911_CONFIG();
    io_config.scl_speed_hz = I2C_SPEED_HZ;
    esp_lcd_panel_io_handle_t io = NULL;
    esp_lcd_touch_handle_t touch = NULL;
    /* The GT9271 answers at 0x5D or 0x14, depending on the INT level at its reset. */
    const uint16_t addresses[] = {ESP_LCD_TOUCH_IO_I2C_GT911_ADDRESS, ESP_LCD_TOUCH_IO_I2C_GT911_ADDRESS_BACKUP};
    for (size_t i = 0; i < sizeof(addresses) / sizeof(addresses[0]) && !touch; ++i) {
        io_config.dev_addr = addresses[i];
        if (esp_lcd_new_panel_io_i2c(s_i2c, &io_config, &io) != ESP_OK) {
            continue;
        }
        if (esp_lcd_touch_new_i2c_gt911(io, &config, &touch) != ESP_OK) {
            esp_lcd_panel_io_del(io);
            io = NULL;
            touch = NULL;
        }
    }
    if (!touch) {
        ESP_LOGE(TAG, "Touch controller did not answer at 0x5D or 0x14; running without touch");
        return NULL;
    }
    const lvgl_port_touch_cfg_t touch_config = {.disp = display, .handle = touch};
    lv_indev_t *indev = lvgl_port_add_touch(&touch_config);
    if (indev) {
        lvgl_port_lock(0);
        s_inject.chip_read = lv_indev_get_read_cb(indev);
        lv_indev_set_read_cb(indev, touch_read);
        lvgl_port_unlock();
    }
    return indev;
}

/* No screen answered (ribbon not connected, or loose). The panel still runs, so the host link, flash and updates
 * work: LVGL lays out and draws the same 1280 x 800 UI into a buffer that nothing scans out. */
static bool s_headless;

static void headless_flush(lv_display_t *display, const lv_area_t *area, uint8_t *pixels)
{
    (void)area;
    (void)pixels;
    lv_display_flush_ready(display);
}

static lv_display_t *headless_start(const bsp_display_cfg_t *cfg)
{
    const uint32_t lines = cfg->buffer_size / BSP_SCREEN_W ? cfg->buffer_size / BSP_SCREEN_W : 40;
    const size_t bytes = (size_t)BSP_SCREEN_W * lines * 2;
    void *buffer = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buffer) {
        ESP_LOGE(TAG, "No memory for the headless display");
        return NULL;
    }
    lvgl_port_lock(0);
    lv_display_t *display = lv_display_create(BSP_SCREEN_W, BSP_SCREEN_H);
    if (display) {
        lv_display_set_color_format(display, LV_COLOR_FORMAT_RGB565);
        lv_display_set_buffers(display, buffer, NULL, bytes, LV_DISPLAY_RENDER_MODE_PARTIAL);
        lv_display_set_flush_cb(display, headless_flush);
    }
    lvgl_port_unlock();
    if (!display) {
        heap_caps_free(buffer);
        return NULL;
    }
    s_headless = true;
    ESP_LOGW(TAG, "No screen answered: running without one (USB link, flash and updates still work)");
    return display;
}

bool bsp_display_headless(void)
{
    return s_headless;
}

/* Wakes the LVGL task at each end of scan, so the pacer starts a frame at once. From the interrupt itself an event
 * group can only be set through the timer task (priority 1, whenever it gets to run): this task does it directly. Only
 * the event bit, never xTaskAbortDelay: that would also cut short a wait inside a frame (the PPA, the scan). */
static void scan_wake_task(void *arg)
{
    SemaphoreHandle_t wake = arg;
    for (;;) {
        if (xSemaphoreTake(wake, portMAX_DELAY) == pdTRUE) {
            lvgl_port_task_wake(LVGL_PORT_EVENT_USER, NULL);
        }
    }
}

static void scan_wake_start(void)
{
    SemaphoreHandle_t wake = xSemaphoreCreateBinary();
    /* Above LVGL (4) and the console (5), on LVGL's core; it runs for a few microseconds a scan. */
    if (wake && xTaskCreatePinnedToCore(scan_wake_task, "scan_wake", 2048, wake, 6, NULL, 0) == pdPASS) {
        frame_pipe_set_scan_wake(wake);
    }
}

void bsp_display_set_initial_rotation(int degrees)
{
    if (degrees == 90 || degrees == 270) {
        s_rotation = degrees;
    }
}

int bsp_display_get_rotation(void)
{
    return s_rotation;
}

esp_err_t bsp_display_set_rotation(int degrees)
{
    if (degrees != 90 && degrees != 270) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_rotation == degrees) {
        return ESP_OK;
    }
    s_rotation = degrees;
    if (!s_headless) {
        const lv_display_rotation_t rot = degrees == 270 ? LV_DISPLAY_ROTATION_270 : LV_DISPLAY_ROTATION_90;
        frame_pipe_set_rotation(rot);
    }
    if (lv_screen_active()) {
        lv_obj_invalidate(lv_screen_active());
    }
    if (lv_layer_top()) {
        lv_obj_invalidate(lv_layer_top());
    }
    if (lv_layer_sys()) {
        lv_obj_invalidate(lv_layer_sys());
    }
    ESP_LOGI(TAG, "Display rotation set to %d", degrees);
    return ESP_OK;
}

lv_display_t *bsp_display_start_with_config(const bsp_display_cfg_t *cfg)
{
    if (lvgl_port_init(&cfg->lvgl_port_cfg) != ESP_OK) {
        ESP_LOGE(TAG, "LVGL port not started");
        return NULL;
    }
    if (bsp_i2c_init() != ESP_OK) {
        ESP_LOGE(TAG, "I2C bus not opened");
        return NULL;
    }
    esp_lcd_panel_io_handle_t io = NULL;
    esp_lcd_panel_handle_t panel = NULL;
    if (screen_new(&io, &panel) != ESP_OK) {
        return headless_start(cfg);
    }

    /* Landscape before anything is laid out: the UI reads 1280 x 800 from LVGL, and LVGL turns the touch points back.
     * The draw buffers are full-width landscape stripes; the PPA turns each into the back frame buffer. */
    (void)io;
    const uint32_t stripe_lines = cfg->buffer_size / BSP_SCREEN_W;
    const uint32_t caps = cfg->flags.buff_spiram ? MALLOC_CAP_SPIRAM
                                                 : (MALLOC_CAP_INTERNAL | (cfg->flags.buff_dma ? MALLOC_CAP_DMA : 0));
    lv_display_t *display = NULL;
    const lv_display_rotation_t initial_rot = s_rotation == 270 ? LV_DISPLAY_ROTATION_270 : LV_DISPLAY_ROTATION_90;
    lvgl_port_lock(0);
    const esp_err_t err = frame_pipe_start(panel, BSP_LCD_H_RES, BSP_LCD_V_RES, initial_rot, stripe_lines, caps, &display);
    lvgl_port_unlock();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "LVGL display not added: %s", esp_err_to_name(err));
        return NULL;
    }

    s_touch = touch_start(display);
    scan_wake_start();
    return display;
}

lv_indev_t *bsp_display_get_input_dev(void)
{
    return s_touch;
}

bool bsp_display_lock(uint32_t timeout_ms)
{
    return lvgl_port_lock(timeout_ms);
}

void bsp_display_unlock(void)
{
    lvgl_port_unlock();
}

void bsp_display_set_dry_run(bool on)
{
    frame_pipe_set_dry_run(on);
}

uint64_t bsp_display_scan_wait_us(void)
{
    return frame_pipe_stats().scan_wait_us;
}

uint32_t bsp_display_stripe_lines(void)
{
    return frame_pipe_stats().stripe_lines;
}

bool bsp_display_draws_in_internal_ram(void)
{
    return frame_pipe_stats().draw_internal;
}

static bool s_glide_allowed = true;

void bsp_display_set_turned(bool on)
{
    turned_draw_set(on);
    lv_obj_invalidate(lv_screen_active());
    lv_obj_invalidate(lv_layer_top());
    lv_obj_invalidate(lv_layer_sys());
}

static bool glide_set(lv_obj_t *under, const lv_area_t *box, lv_color_t bg, lv_draw_buf_t *const *pictures,
                      const int32_t *x, bool once)
{
    if (!under || !box || !s_glide_allowed) {
        frame_pipe_set_glide(NULL);
        return false;
    }
    frame_pipe_glide_t glide = {.under = under, .box = *box, .bg = lv_color_to_u16(bg), .once = once};
    for (int i = 0; i < 2; ++i) {
        const lv_draw_buf_t *picture = pictures[i];
        if (!picture) {
            continue;
        }
        if (!turned_picture_known(picture->data)) {
            frame_pipe_set_glide(NULL);
            return false;
        }
        glide.pic[glide.n++] = (frame_pipe_glide_pic_t){
            .data = picture->data, .w = (int32_t)picture->header.w, .h = (int32_t)picture->header.h, .x = x[i]};
    }
    if (glide.n == 2 && glide.pic[1].x < glide.pic[0].x) {  /* left to right */
        const frame_pipe_glide_pic_t first = glide.pic[1];
        glide.pic[1] = glide.pic[0];
        glide.pic[0] = first;
    }
    frame_pipe_set_glide(&glide);
    return true;
}

bool bsp_display_glide(lv_obj_t *under, const lv_area_t *box, lv_color_t bg, lv_draw_buf_t *const *pictures,
                       const int32_t *x)
{
    return glide_set(under, box, bg, pictures, x, false);
}

bool bsp_display_show_picture(lv_obj_t *under, const lv_area_t *box, lv_color_t bg, lv_draw_buf_t *picture, int32_t x)
{
    lv_draw_buf_t *const pictures[2] = {picture, NULL};
    const int32_t at[2] = {x, 0};
    return picture && glide_set(under, box, bg, pictures, at, true);
}

void bsp_display_cull_children(lv_obj_t *parent)
{
    frame_pipe_cull_children(parent);
}

void bsp_display_allow_glide(bool on)
{
    s_glide_allowed = on;
    if (!on) {
        frame_pipe_set_glide(NULL);
    }
}

bool bsp_display_picture_turn(lv_draw_buf_t *picture)
{
    return picture && picture->header.cf == LV_COLOR_FORMAT_RGB565 &&
           turned_picture_make(picture->data, (int32_t)picture->header.w, (int32_t)picture->header.h,
                               (int32_t)picture->header.stride);
}

bool bsp_display_picture_begin(lv_draw_buf_t *picture)
{
    return picture && picture->header.cf == LV_COLOR_FORMAT_RGB565 &&
           turned_picture_begin(picture->data, (int32_t)picture->header.w, (int32_t)picture->header.h,
                                (int32_t)picture->header.stride);
}

void bsp_display_picture_put(lv_draw_buf_t *picture, const lv_draw_buf_t *band, int32_t y)
{
    if (picture && band && band->header.cf == LV_COLOR_FORMAT_RGB565 && band->header.w == picture->header.w) {
        turned_picture_put(picture->data, band->data, (int32_t)band->header.stride, y, (int32_t)band->header.h);
    }
}

void bsp_display_picture_forget(const lv_draw_buf_t *picture)
{
    if (picture) {
        turned_picture_forget(picture->data);
    }
}

int bsp_display_bench_flush(char *json, size_t size)
{
    return frame_pipe_bench_flush(json, size);
}

void bsp_display_set_tile_cuts(const int16_t *xs, int nx, const int16_t *ys, int ny)
{
    if (nx <= 0 && ny <= 0) {
        static const int16_t columns[] = {160, 320, 480, 640, 800, 960, 1120};
        frame_pipe_set_tile_cuts(columns, sizeof(columns) / sizeof(columns[0]), NULL, 0);
        return;
    }
    frame_pipe_set_tile_cuts(xs, nx, ys, ny);
}

int bsp_display_trace_json(char *json, size_t size)
{
    EXT_RAM_BSS_ATTR static frame_pipe_trace_t frames[256];
    const int n = frame_pipe_trace_take(frames, 256);
    size_t at = 0;
    at += (size_t)snprintf(json + at, size - at, "{\"frames\":[");
    for (int i = 0; i < n && at + 400 < size; ++i) {  /* [start ms, draw ms, scans late, px, scan shown on, lag ms, wait ms] */
        const frame_pipe_trace_t *f = &frames[i];
        const int late = !f->shown_scan ? 0 : !f->paced_scan ? -1 : (int)(f->shown_scan - f->paced_scan);
        at += (size_t)snprintf(json + at, size - at, "%s[%.1f,%.2f,%d,%u,%u,%.2f,%.2f]", i ? "," : "",
                               f->start_us / 1000.0, f->took_us / 1000.0, late, (unsigned)f->px, (unsigned)f->shown_scan,
                               f->lag_us / 1000.0, f->wait_us / 1000.0);
    }
    const frame_pipe_stats_t st = frame_pipe_stats();
    at += (size_t)snprintf(json + at, size - at,
                           "],\"stats\":{\"frames\":%u,\"stripes\":%u,\"scanWaitMs\":%.1f,\"scanTimeouts\":%u,"
                           "\"ppaTimeouts\":%u,\"ppaErrors\":%u,\"missed\":%u,\"fallbacks\":%u,\"syncedPx\":%llu,"
                           "\"syncedAheadPx\":%llu,\"glideFrames\":%u,\"glidePx\":%llu,\"culled\":%u}}",
                           (unsigned)st.frames, (unsigned)st.stripes, st.scan_wait_us / 1000.0, (unsigned)st.scan_timeouts,
                           (unsigned)st.ppa_timeouts, (unsigned)st.ppa_errors, (unsigned)st.scans_missed,
                           (unsigned)st.pace_fallbacks, (unsigned long long)st.synced_px,
                           (unsigned long long)st.synced_ahead_px, (unsigned)st.glide_frames,
                           (unsigned long long)st.glide_px, (unsigned)st.culled);
    return n;
}

uint32_t bsp_display_scan_age_us(void)
{
    return frame_pipe_scan_age_us();
}

float bsp_display_refresh_hz(void)
{
    return s_refresh_hz;
}

bool bsp_display_draws_turned(void)
{
    return turned_draw_on();
}
