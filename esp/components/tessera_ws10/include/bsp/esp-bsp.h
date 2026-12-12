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
i2c_master_bus_handle_t bsp_i2c_get_handle(void);

/* Starts LVGL, the screen (turned to landscape, backlight off) and touch. Returns NULL when the screen did not start;
 * without touch the screen still runs. */
lv_display_t *bsp_display_start_with_config(const bsp_display_cfg_t *cfg);
lv_indev_t *bsp_display_get_input_dev(void);
/* The most fingers on the glass at once during the touch that is down now (or the last one): 0 before any touch.
 * The UI tells a two-finger swipe from a one-finger one by it; LVGL itself only follows the first finger. */
int bsp_touch_peak_fingers(void);
/* The fingers in the latest read that found any (a gap with none is not reported by the driver). */
int bsp_touch_fingers_now(void);

/* Backlight, 0 to 100 %. */
esp_err_t bsp_display_brightness_set(int brightness_percent);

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
/* Times the PPA, DMA and CPU copies a frame needs, on the board only, and writes one JSON object to `json`.
 * Call it with the display lock held: it uses the PPA and the memory bus, and LVGL must not draw meanwhile. */
esp_err_t bsp_display_bench_memory(char *json, size_t size);

#ifdef __cplusplus
}
#endif
