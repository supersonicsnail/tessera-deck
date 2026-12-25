/* The frame pipeline of the Waveshare 10.1" screen: LVGL stripes, turned by the PPA into two frame buffers that swap
 * at the end of a scan (frame_pipe.c). Private to this component. */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "esp_lcd_types.h"
#include "lvgl.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t frames;         /* frames put on the glass */
    uint32_t stripes;        /* stripes LVGL flushed */
    uint64_t flushed_px;     /* pixels LVGL drew and the PPA turned */
    uint64_t synced_px;      /* pixels copied from the front buffer to bring the back one up to date */
    uint64_t synced_ahead_px;/* ... of them, copied ahead of time while nothing was being drawn */
    uint64_t scan_wait_us;   /* time spent waiting for the panel to finish showing the old front buffer */
    uint32_t scan_timeouts, ppa_timeouts, ppa_errors;
    uint32_t scans_missed;   /* ends of scan the pacer never saw (a frame took longer than a scan) */
    uint32_t pace_fallbacks; /* frames drawn without an end of scan (the panel was not scanning) */
    uint32_t stripe_lines;   /* lines per draw buffer */
    bool draw_internal;      /* the draw buffers are in internal RAM (false: they fell back to PSRAM) */
    uint32_t glide_frames;   /* frames whose glide box the PPA put together from pictures */
    uint64_t glide_px;       /* pixels it copied for them */
    uint32_t culled;         /* children a tile skipped (frame_pipe_cull_children) */
} frame_pipe_stats_t;

/* Creates the LVGL display: panel_w x panel_h as the panel scans, turned by `rotation`, drawn in full-width stripes of
 * `stripe_lines` lines into two buffers with `buffer_caps` (PSRAM if that memory is short). Needs a DPI panel made
 * with two frame buffers. */
esp_err_t frame_pipe_start(esp_lcd_panel_handle_t panel, int32_t panel_w, int32_t panel_h, lv_display_rotation_t rotation,
                           uint32_t stripe_lines, uint32_t buffer_caps, lv_display_t **out);
/* True once after a start on which no transfer to the screen ever ended. The caller then starts without the screen, so
 * the host link stays up instead of the panel restarting in a loop. */
bool frame_pipe_stalled_at_start(void);
/* How long ago the panel's last end of scan was: a frame begun late in a scan ends after the next. */
uint32_t frame_pipe_scan_age_us(void);
/* Switches between 90 and 270 degrees live. Call with the LVGL display lock held; marks both frame buffers dirty. */
void frame_pipe_set_rotation(lv_display_rotation_t rotation);
frame_pipe_stats_t frame_pipe_stats(void);

/* Speed tests only (FQ_BENCH): LVGL draws as usual but nothing reaches the frame buffers, so a refresh then costs the
 * drawing alone. Turn it off and redraw the whole screen afterwards: the glass kept the last real frame. */
void frame_pipe_set_dry_run(bool on);

/* A swipe's frames put together by the PPA from pictures already turned (turned_draw.c), not drawn by LVGL: the box
 * (landscape) is taken out of what LVGL draws, as long as nothing is drawn over `under` there. Each picture is as
 * tall as the box and placed at landscape x; the rest of the box is `bg`. NULL: off. */
typedef struct {
    const void *data;
    int32_t w, h, x;
} frame_pipe_glide_pic_t;
typedef struct {
    lv_obj_t *under;    /* the object whose drawing the glide stands in for */
    lv_area_t box;
    uint16_t bg;        /* RGB565 */
    int n;
    frame_pipe_glide_pic_t pic[2];
    bool once;          /* for the next frame only (a picture shown in place of a full redraw) */
} frame_pipe_glide_t;
void frame_pipe_set_glide(const frame_pipe_glide_t *glide);

/* Lets each tile skip the children of `parent` it cannot touch without LVGL looking up their styles (see frame_pipe.c,
 * "culling"). For widgets with many children side by side: the keys, the rail, lists. */
void frame_pipe_cull_children(lv_obj_t *parent);

/* Where the screen may be cut into tiles: sorted landscape x and y positions a tile may start at. A layout's own lines
 * (key columns and rows) keep each widget in one tile. None at all: columns as wide as a key. */
void frame_pipe_set_tile_cuts(const int16_t *xs, int nx, const int16_t *ys, int ny);

/* A semaphore given at every end of scan, from the interrupt: the board wakes the LVGL task with it, so a frame starts
 * right after the scan instead of at the task's next poll (up to 2 ms later). */
void frame_pipe_set_scan_wake(SemaphoreHandle_t wake);

/* Speed test (FQ_FLUSH, frame_pipe_bench.inc): a full frame of PPA flushes per tile shape and burst length, ms scaled to the whole frame.
 * Hold the display lock; the back frame buffer is left with garbage, so redraw the whole screen afterwards. */
int frame_pipe_bench_flush(char *json, size_t size);

/* One frame as the trace (FQ_TRACE) keeps it: when it started (the pacer acting on an end of scan, µs clock, low 32
 * bits), how long until its last stripe was in the back buffer, the ends of scan from the one it was drawn for to the one
 * that put it on the glass (1: in time for the next scan, a locked frame rate; 0: not shown yet), and pixels drawn. */
typedef struct {
    uint32_t start_us;
    uint32_t took_us;
    uint32_t paced_scan;   /* the end of scan the frame was drawn for */
    uint32_t shown_scan;   /* the end of scan after which it was on the glass (0: not yet) */
    uint32_t px;
    uint16_t lag_us;       /* from the end of scan to the frame's start (the pacer waking) */
    uint16_t wait_us;      /* ... and spent waiting for the back buffer to leave the glass */
} frame_pipe_trace_t;

/* The frames finished since the last call (the oldest first; at most `max`, the newest kept when more). */
int frame_pipe_trace_take(frame_pipe_trace_t *out, int max);

#ifdef __cplusplus
}
#endif
