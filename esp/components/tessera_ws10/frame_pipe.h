/* The frame pipeline of the Waveshare 10.1" screen: LVGL stripes, turned by the PPA into two frame buffers that swap
 * at the end of a scan (frame_pipe.c). Private to this component. */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "esp_lcd_types.h"
#include "lvgl.h"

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
} frame_pipe_stats_t;

/* Creates the LVGL display: panel_w x panel_h as the panel scans, turned by `rotation`, drawn in full-width stripes of
 * `stripe_lines` lines into two buffers with `buffer_caps` (PSRAM if that memory is short). Needs a DPI panel made
 * with two frame buffers. */
esp_err_t frame_pipe_start(esp_lcd_panel_handle_t panel, int32_t panel_w, int32_t panel_h, lv_display_rotation_t rotation,
                           uint32_t stripe_lines, uint32_t buffer_caps, lv_display_t **out);
frame_pipe_stats_t frame_pipe_stats(void);

/* Speed tests only (FQ_BENCH): LVGL draws as usual but nothing reaches the frame buffers, so a refresh then costs the
 * drawing alone. Turn it off and redraw the whole screen afterwards: the glass kept the last real frame. */
void frame_pipe_set_dry_run(bool on);

#ifdef __cplusplus
}
#endif
