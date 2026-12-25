/*
 * Tessera board support: Waveshare ESP32-P4-WIFI6-DB + Waveshare 10.1-DSI-TOUCH-A (docs/WS10.md).
 *
 * Screen: JD9365 over 2-lane MIPI DSI at 1500 Mbit/s per lane, 800 x 1280 at 60 Hz, turned to 1280 x 800 by the PPA
 *         into two frame buffers that swap at the end of a scan (frame_pipe.c).
 * Touch: GT9271 (GT911 driver) at I2C 0x5D or 0x14, polled; the 22-pin DSI connector has no INT or RESET line.
 * Backlight: the screen's MCU at I2C 0x45, register 0x96, 0 to 255.
 * I2C: port 1 on GPIO7 (SDA) / GPIO8 (SCL), shared by touch, backlight and the panel driver's power sequence.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "driver/i2c_master.h"
#include "lvgl.h"
#include "esp_lvgl_port.h"
#include "bsp/display.h"
#include "bsp/brightness_curve.h"

#ifdef __cplusplus
extern "C" {
#endif

#define BSP_I2C_NUM     (1)
#define BSP_I2C_SDA     (GPIO_NUM_7)
#define BSP_I2C_SCL     (GPIO_NUM_8)

typedef struct {
    lvgl_port_cfg_t lvgl_port_cfg;  /* LVGL task, stack and timer */
    uint32_t buffer_size;           /* pixels in each of the two LVGL draw buffers: a whole number of 1280-pixel lines */
    struct {
        unsigned int buff_dma: 1;    /* draw buffers in DMA-capable memory */
        unsigned int buff_spiram: 1; /* draw buffers in PSRAM */
    } flags;
} bsp_display_cfg_t;

/* Opens the I2C bus (port 1, GPIO7/8). Called by everything that uses it; the first call opens it. */
esp_err_t bsp_i2c_init(void);

/* Starts LVGL, the screen (turned to landscape, backlight off) and touch. Returns NULL when the screen did not start;
 * without touch the screen still runs. */
lv_display_t *bsp_display_start_with_config(const bsp_display_cfg_t *cfg);
/* The most fingers on the glass at once during the touch that is down now (or the last one): 0 before any touch.
 * The UI tells a two-finger swipe from a one-finger one by it; LVGL itself only follows the first finger. */
int bsp_touch_peak_fingers(void);
/* The fingers in the latest read that found any (a gap with none is not reported by the driver). */
int bsp_touch_fingers_now(void);
/* Speed tests (FQ_SWIPE): one finger down at x0,y0 (landscape), moved evenly to x1,y1 over move_ms, held there hold_ms,
 * then lifted, in place of the touch chip. False without touch or with a point off the screen. */
bool bsp_touch_inject(int32_t x0, int32_t y0, int32_t x1, int32_t y1, uint32_t move_ms, uint32_t hold_ms);

/* Landscape rotation, 90 or 270 degrees (default CONFIG_TESSERA_DISPLAY_ROTATION).
 * Call bsp_display_set_initial_rotation() before bsp_display_start_with_config(), or
 * bsp_display_set_rotation() at runtime with the display lock held. */
void bsp_display_set_initial_rotation(int degrees);
int bsp_display_get_rotation(void);
esp_err_t bsp_display_set_rotation(int degrees);

/* Backlight, 0 to 100 % through a gamma 2.2 curve (bsp_brightness_gamma).
 * bsp_display_brightness_set() applies immediately and cancels any active fade.
 * bsp_display_brightness_fade() ramps smoothly (~60 steps/s) driven by bsp_display_brightness_tick(). */
#define BSP_BRIGHTNESS_FADE_MS      (300U)
#define BSP_BRIGHTNESS_AWAY_FADE_MS (600U)
esp_err_t bsp_display_brightness_set(int brightness_percent);
esp_err_t bsp_display_brightness_fade(int target_percent, uint32_t duration_ms);
void bsp_display_brightness_tick(int64_t now_us);
bool bsp_display_brightness_fading(void);

/* Panel display sleep-in / sleep-out (JD9365 via esp_lcd_panel_disp_on_off; leaves MCU power 0x95 untouched). */
esp_err_t bsp_display_set_panel_on(bool on);
bool bsp_display_is_panel_on(void);

/* LVGL lock: 0 waits for ever. */
bool bsp_display_lock(uint32_t timeout_ms);
void bsp_display_unlock(void);

/* Speed tests (FQ_BENCH). Dry run: LVGL draws, nothing reaches the screen; redraw everything after turning it off. */
void bsp_display_set_dry_run(bool on);
uint64_t bsp_display_scan_wait_us(void);    /* total time spent waiting for the panel's scan, since boot */
uint32_t bsp_display_stripe_lines(void);    /* lines in each LVGL draw buffer */
bool bsp_display_draws_in_internal_ram(void);
/* Stripes drawn already turned to the panel (the default; flat copies to the frame buffer) or drawn upright and turned
 * by the PPA. Hold the display lock; the whole screen is redrawn with the new path. For speed and pixel comparisons. */
void bsp_display_set_turned(bool on);
/* A swipe's frames put together by the DMA2D from turned pictures, in place of LVGL drawing `under` (ui.cpp, "Swipes"):
 * the pictures at landscape x on `bg`, inside `box`. False, and LVGL draws it, when it cannot (NULL `under`: off). */
bool bsp_display_glide(lv_obj_t *under, const lv_area_t *box, lv_color_t bg, lv_draw_buf_t *const *pictures,
                       const int32_t *x);
/* The next frame shows `picture` (turned, made with bsp_display_picture_turn) at x in `box` in place of drawing `under`:
 * a whole area back on the glass in one DMA2D copy (the keys when their view comes back). One frame only. */
bool bsp_display_show_picture(lv_obj_t *under, const lv_area_t *box, lv_color_t bg, lv_draw_buf_t *picture, int32_t x);
/* Tests: false makes LVGL draw every swipe frame (and every picture shown), to compare the two. */
void bsp_display_allow_glide(bool on);
/* Full redraws walk the widgets once per tile: let them skip the children of `parent` a tile cannot touch. */
void bsp_display_cull_children(lv_obj_t *parent);
bool bsp_display_draws_turned(void);
/* A picture the UI keeps to draw opaque and whole (a page for a swipe): rearranged for the turned stripes so it is
 * copied a column at a time (turned_draw.h). Forget it before freeing it. */
bool bsp_display_picture_turn(lv_draw_buf_t *picture);
/* A tall picture made turned from the start, a band at a time (no second full-size buffer): begin() keeps `picture`
 * (not drawn yet), put() fills its rows y.. from `band` (an upright RGB565 draw buffer as wide). False: not turned. */
bool bsp_display_picture_begin(lv_draw_buf_t *picture);
void bsp_display_picture_put(lv_draw_buf_t *picture, const lv_draw_buf_t *band, int32_t y);
void bsp_display_picture_forget(const lv_draw_buf_t *picture);
/* True when no screen answered at start and the UI draws into a buffer nothing shows (bsp_display_start). */
bool bsp_display_headless(void);
float bsp_display_refresh_hz(void);         /* the panel's scan rate from its timing (0 before the display starts) */
uint32_t bsp_display_scan_age_us(void);  /* since the panel's last end of scan */
/* Times the PPA, DMA and CPU copies a frame needs, on the board only, and writes one JSON object to `json`.
 * Call it with the display lock held: it uses the PPA and the memory bus, and LVGL must not draw meanwhile. */
esp_err_t bsp_display_bench_memory(char *json, size_t size);
/* The frames put on the glass since the last call, as a JSON array (FQ_TRACE): [start ms, draw ms, scans late, px]
 * each, where "scans late" 1 is in time for the next scan (a locked frame rate) and 2 or more are refreshes missed. */
int bsp_display_trace_json(char *json, size_t size);
/* Where the screen may be cut into tiles for drawing: sorted landscape x and y lines between the cards on show (key
 * columns and rows). Each tile is drawn whole, so a widget inside one is drawn once a frame. Speed only; none: columns. */
void bsp_display_set_tile_cuts(const int16_t *xs, int nx, const int16_t *ys, int ny);
/* Speed test: PSRAM to PSRAM copies by the AXI GDMA and the DMA2D (FQ_COPY). Board only. */
int bsp_display_bench_copy(char *json, size_t size);
/* Speed test: a full frame of flushes per tile shape (FQ_FLUSH). Hold the lock; redraw the whole screen afterwards. */
int bsp_display_bench_flush(char *json, size_t size);
/* Sampling profiler (FQ_PROF, prof_sampler.c): start clears and samples both cores' program counters at about 4.7 kHz
 * into PSRAM until stop; samples() gives one core's. Board only (the virtual panel answers false / none). */
bool bsp_prof_start(void);
void bsp_prof_stop(void);
int bsp_prof_samples(int core, const uint32_t **pcs);
/* The LVGL timeline (bsp/lv_timeline.h): four words an event: µs, tag (a string), task, core << 1 | begin. A value has
 * the value in place of the task, and bit 8 set in the last word. */
void bsp_tl_rec(const char *tag, int phase);
void bsp_tl_val(const char *tag, uint32_t value);
bool bsp_tl_start(void);
void bsp_tl_stop(void);
int bsp_tl_events(const uint32_t **words);

#ifdef __cplusplus
}
#endif
