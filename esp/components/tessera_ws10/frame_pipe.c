/*
 * The way a frame gets from LVGL to the glass (docs/WS10.md, "Frame pipeline").
 *
 * The panel scans out 800 x 1280 portrait; the UI is 1280 x 800 landscape. LVGL draws changed areas in landscape
 * stripes into two draw buffers. Each stripe is turned by the PPA straight into the BACK frame buffer, while LVGL draws
 * the next stripe into the other draw buffer. After the frame's last stripe the back buffer becomes the front one at the
 * end of the panel's current scan, so the glass only ever shows whole frames: no tearing, and no page that appears
 * stripe by stripe.
 *
 * The two frame buffers take turns, so the back one holds the frame before last. The areas the last frame changed are
 * copied into it from the front buffer ahead of time, a band of rows at a time, while nothing is being drawn (after a
 * whole new screen that is the whole 2 MB, which the PPA needs tens of milliseconds for: done at the start of the next
 * frame, as it used to be, the first tap after a page change waited for it). Whatever is still owed when a frame starts
 * is copied then, unless the frame redraws it anyway.
 *
 * Nothing here waits for the panel unless it must: the swap is requested at the end of a frame and only the next
 * frame, which needs the old front buffer back, waits for the scan to finish (at most one refresh, 16.7 ms at 60 Hz).
 *
 * Frames are paced by the panel, not by LVGL's free-running 15 ms timer (a timer that drifts against the scan makes
 * motion uneven even when every frame is fast). Right after each end of scan the LVGL task reads the touch, moves the
 * animations to the time of that scan (LVGL's vsync mode for animations) and draws what changed, so every frame shown
 * is one scan later than the last and its animations moved by exactly one scan's time. If the panel stops scanning, a
 * fallback keeps the UI going at 20 Hz.
 */
#include "frame_pipe.h"

#include <string.h>
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_panel_ops.h"
#include "driver/ppa.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "lvgl_private.h"  /* the display's list of invalidated areas, read at the start of each frame */
#include "turned_draw.h"

static const char *TAG = "frame";

#define MAX_AREAS LV_INV_BUF_SIZE
/* A turned stripe should take well under a millisecond, a scan 16.7 ms. These only stop a stuck PPA or panel from
 * freezing the UI for good. */
#define PPA_TIMEOUT_MS   100
#define SCAN_TIMEOUT_MS  100
/* The pacer looks for a new end of scan this often (the LVGL task's own loop adds a tick), and draws anyway after
 * PACE_FALLBACK_MS without one. */
#define PACE_POLL_MS      1
#define PACE_FALLBACK_MS  50
/* Rows of the panel copied ahead per step: 64 x 800 pixels, about 4 ms of PPA time from PSRAM (86 ns a pixel,
 * lvgl/lvgl#9590), so a frame that becomes due waits at most that long. */
#define SYNC_STEP_ROWS    64
/* Internal RAM the draw buffers must leave free (the blend tiles, task stacks, drivers and every small allocation the
 * application makes later). Taller stripes are tried first and given up for shorter ones if they would leave less. */
#define INTERNAL_RESERVE  (128 * 1024)
#define MIN_STRIPE_LINES  32

typedef struct {
    lv_display_t *display;
    esp_lcd_panel_handle_t panel;
    ppa_client_handle_t ppa;
    uint16_t *fb[2];
    size_t fb_bytes;
    int32_t fb_w, fb_h;         /* the panel's own (portrait) size */
    int back;                   /* index of the frame buffer being drawn */
    SemaphoreHandle_t stripe_done;   /* given by the PPA when a stripe is in the back buffer */
    SemaphoreHandle_t scan_done;     /* given at the end of the scan that follows a swap */
    volatile bool swap_pending;      /* a swap was requested and the old front buffer may still be on the glass */
    bool in_frame;                   /* a stripe of the current frame has already been flushed */
    lv_area_t changed[MAX_AREAS];    /* panel areas the frame on the glass changed; the back buffer lacks them */
    int changed_n;                   /* -1: the whole screen */
    lv_area_t drawing[MAX_AREAS];    /* panel areas the frame being drawn covers */
    int drawing_n;
    frame_pipe_stats_t stats;
    volatile bool dry_run;           /* speed tests: draw, but keep the frame buffers out of it */

    /* Pacing (see the top of this file). */
    volatile uint32_t scans;         /* ends of scan so far, counted by the interrupt */
    volatile uint32_t scan_at_us;    /* when the last one happened, low 32 bits of the µs clock: one store, so
                                      * pace() never reads half of an update (a 64-bit value takes two) */
    uint32_t paced_scan;             /* the end of scan the pacer last acted on */
    int64_t paced_at_us;
    lv_timer_t *pacer;
    bool frame_clock;                /* LVGL's clock reads frame_ms while the animations move */
    uint32_t frame_ms;
    uint32_t last_tick;              /* LVGL's clock never runs backwards */
} pipe_t;

static pipe_t s_pipe;

/* ------------------------------------------------------------------------------------------------- interrupts */

static IRAM_ATTR bool on_stripe_done(ppa_client_handle_t client, ppa_event_data_t *event, void *user)
{
    (void)client;
    (void)event;
    pipe_t *pipe = (pipe_t *)user;
    if (!pipe) {
        return false;  /* a blocking operation: its caller already knows it is done */
    }
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(pipe->stripe_done, &woken);
    return woken == pdTRUE;
}

/* Called at the end of every scan, after the DMA has been pointed at the frame buffer to show next. */
static IRAM_ATTR bool on_scan_done(esp_lcd_panel_handle_t panel, esp_lcd_dpi_panel_event_data_t *event, void *user)
{
    (void)panel;
    (void)event;
    pipe_t *pipe = (pipe_t *)user;
    pipe->scan_at_us = (uint32_t)esp_timer_get_time();
    pipe->scans = pipe->scans + 1;
    if (!pipe->swap_pending) {
        return false;
    }
    pipe->swap_pending = false;
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(pipe->scan_done, &woken);
    return woken == pdTRUE;
}

/* --------------------------------------------------------------------------------------------------- helpers */

static bool covers(const lv_area_t *outer, const lv_area_t *inner)
{
    return inner->x1 >= outer->x1 && inner->y1 >= outer->y1 && inner->x2 <= outer->x2 && inner->y2 <= outer->y2;
}

/* Copy one panel area from the front buffer into the back buffer with the PPA (no turn). */
static void copy_from_front(pipe_t *pipe, const lv_area_t *area)
{
    const ppa_srm_oper_config_t op = {
        .in = {
            .buffer = pipe->fb[!pipe->back],
            .pic_w = (uint32_t)pipe->fb_w,
            .pic_h = (uint32_t)pipe->fb_h,
            .block_w = (uint32_t)lv_area_get_width(area),
            .block_h = (uint32_t)lv_area_get_height(area),
            .block_offset_x = (uint32_t)area->x1,
            .block_offset_y = (uint32_t)area->y1,
            .srm_cm = PPA_SRM_COLOR_MODE_RGB565,
        },
        .out = {
            .buffer = pipe->fb[pipe->back],
            .buffer_size = (uint32_t)pipe->fb_bytes,
            .pic_w = (uint32_t)pipe->fb_w,
            .pic_h = (uint32_t)pipe->fb_h,
            .block_offset_x = (uint32_t)area->x1,
            .block_offset_y = (uint32_t)area->y1,
            .srm_cm = PPA_SRM_COLOR_MODE_RGB565,
        },
        .rotation_angle = PPA_SRM_ROTATION_ANGLE_0,
        .scale_x = 1.0f,
        .scale_y = 1.0f,
        .mode = PPA_TRANS_MODE_BLOCKING,
        .user_data = NULL,
    };
    if (ppa_do_scale_rotate_mirror(pipe->ppa, &op) != ESP_OK) {
        ESP_LOGW(TAG, "copy of %d,%d %dx%d failed", (int)area->x1, (int)area->y1, (int)lv_area_get_width(area),
                 (int)lv_area_get_height(area));
        return;
    }
    pipe->stats.synced_px += (uint64_t)lv_area_get_size(area);
}

/* One step of bringing the back buffer up to date ahead of time: only while the panel no longer shows it, no frame is
 * being drawn and nothing waits to be drawn. */
static void sync_ahead(pipe_t *pipe)
{
    if (pipe->dry_run || pipe->swap_pending || pipe->in_frame || pipe->changed_n == 0) {
        return;
    }
    if (pipe->changed_n < 0) {
        const lv_area_t whole = {0, 0, pipe->fb_w - 1, pipe->fb_h - 1};
        pipe->changed[0] = whole;
        pipe->changed_n = 1;
    }
    lv_area_t *owed = &pipe->changed[pipe->changed_n - 1];
    lv_area_t step = *owed;
    step.y2 = LV_MIN(owed->y2, owed->y1 + SYNC_STEP_ROWS - 1);
    copy_from_front(pipe, &step);
    pipe->stats.synced_ahead_px += (uint64_t)lv_area_get_size(&step);
    if (step.y2 == owed->y2) {
        --pipe->changed_n;
    } else {
        owed->y1 = step.y2 + 1;
    }
}

/* The first stripe of a frame: wait until the back buffer is off the glass, then bring it up to date. */
static void begin_frame(pipe_t *pipe, lv_display_t *display)
{
    if (!pipe->swap_pending) {
        xSemaphoreTake(pipe->scan_done, 0);  /* the end of scan came before this check: nothing to wait for */
    } else {
        const int64_t started = esp_timer_get_time();
        if (xSemaphoreTake(pipe->scan_done, pdMS_TO_TICKS(SCAN_TIMEOUT_MS)) != pdTRUE) {
            pipe->swap_pending = false;  /* the panel stopped: draw on rather than freeze */
            ++pipe->stats.scan_timeouts;
        }
        pipe->stats.scan_wait_us += (uint64_t)(esp_timer_get_time() - started);
    }

    /* The areas this frame draws, turned to the panel's orientation. */
    pipe->drawing_n = 0;
    for (uint32_t i = 0; i < display->inv_p && pipe->drawing_n < MAX_AREAS; ++i) {
        if (display->inv_area_joined[i]) {
            continue;
        }
        lv_area_t area = display->inv_areas[i];
        lv_display_rotate_area(display, &area);
        pipe->drawing[pipe->drawing_n++] = area;
    }

    if (pipe->changed_n < 0) {
        const lv_area_t whole = {0, 0, pipe->fb_w - 1, pipe->fb_h - 1};
        pipe->changed[0] = whole;
        pipe->changed_n = 1;
    }
    for (int i = 0; i < pipe->changed_n; ++i) {
        bool redrawn = false;
        for (int j = 0; j < pipe->drawing_n && !redrawn; ++j) {
            redrawn = covers(&pipe->drawing[j], &pipe->changed[i]);
        }
        if (!redrawn) {
            copy_from_front(pipe, &pipe->changed[i]);
        }
    }
    pipe->changed_n = 0;
}

/* After the last stripe: show the back buffer from the next scan on. */
static void end_frame(pipe_t *pipe)
{
    /* Only the rows this frame touched need a cache write-back (the PPA wrote them by DMA, so it is cheap). */
    int32_t top = pipe->fb_h, bottom = 0;
    for (int i = 0; i < pipe->drawing_n; ++i) {
        top = LV_MIN(top, pipe->drawing[i].y1);
        bottom = LV_MAX(bottom, pipe->drawing[i].y2 + 1);
    }
    if (bottom <= top) {
        top = 0;
        bottom = pipe->fb_h;
    }
    esp_lcd_panel_draw_bitmap(pipe->panel, 0, top, pipe->fb_w, bottom, pipe->fb[pipe->back]);
    /* No swap is pending here, so a signal still in the semaphore is stale: an end of scan that raced a timed-out wait in
     * begin_frame. Left in, it would let the next begin_frame draw into the buffer still on the glass (a torn frame). */
    xSemaphoreTake(pipe->scan_done, 0);
    /* Set after the call: an end of scan between the two then costs one extra refresh of waiting, never a torn frame. */
    pipe->swap_pending = true;

    memcpy(pipe->changed, pipe->drawing, sizeof(lv_area_t) * (size_t)pipe->drawing_n);
    pipe->changed_n = pipe->drawing_n < MAX_AREAS ? pipe->drawing_n : -1;
    pipe->back = !pipe->back;
    pipe->in_frame = false;
    ++pipe->stats.frames;
}

/* ------------------------------------------------------------------------------------------------- LVGL hooks */

static void flush(lv_display_t *display, const lv_area_t *area, uint8_t *pixels)
{
    pipe_t *pipe = &s_pipe;
    if (pipe->dry_run) {
        lv_display_flush_ready(display);
        return;
    }
    if (!pipe->in_frame) {
        pipe->in_frame = true;
        begin_frame(pipe, display);
    }

    const int32_t w = lv_area_get_width(area), h = lv_area_get_height(area);
    lv_area_t target = *area;
    lv_display_rotate_area(display, &target);
    const bool last = lv_display_flush_is_last(display);
    /* Drawn turned (turned_draw.c): the stripe is already h wide and w tall, a flat copy. Else the PPA turns it. */
    const bool turned = turned_draw_on();
    const uint32_t in_w = (uint32_t)(turned ? h : w), in_h = (uint32_t)(turned ? w : h);
    const ppa_srm_oper_config_t op = {
        .in = {
            .buffer = pixels,
            .pic_w = in_w,
            .pic_h = in_h,
            .block_w = in_w,
            .block_h = in_h,
            .srm_cm = PPA_SRM_COLOR_MODE_RGB565,
        },
        .out = {
            .buffer = pipe->fb[pipe->back],
            .buffer_size = (uint32_t)pipe->fb_bytes,
            .pic_w = (uint32_t)pipe->fb_w,
            .pic_h = (uint32_t)pipe->fb_h,
            .block_offset_x = (uint32_t)target.x1,
            .block_offset_y = (uint32_t)target.y1,
            .srm_cm = PPA_SRM_COLOR_MODE_RGB565,
        },
        /* LVGL's rotation steps and the PPA's angles have the same values (esp_lvgl_port relies on this too). */
        .rotation_angle = turned ? PPA_SRM_ROTATION_ANGLE_0 : (ppa_srm_rotation_angle_t)lv_display_get_rotation(display),
        .scale_x = 1.0f,
        .scale_y = 1.0f,
        /* The last stripe must be in place before the swap; the others finish while LVGL draws on. */
        .mode = last ? PPA_TRANS_MODE_BLOCKING : PPA_TRANS_MODE_NON_BLOCKING,
        .user_data = last ? NULL : pipe,
    };
    pipe->stats.flushed_px += (uint64_t)w * (uint64_t)h;
    ++pipe->stats.stripes;
    const esp_err_t err = ppa_do_scale_rotate_mirror(pipe->ppa, &op);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "stripe %dx%d at %d,%d not turned: %s", (int)w, (int)h, (int)area->x1, (int)area->y1,
                 esp_err_to_name(err));
        ++pipe->stats.ppa_errors;
    }
    if (last || err != ESP_OK) {
        if (last) {
            end_frame(pipe);
        }
        lv_display_flush_ready(display);  /* LVGL then does not call wait() for this one */
    }
}

/* LVGL needs a draw buffer back: sleep until the PPA is done with it instead of spinning on core 0. */
static void wait(lv_display_t *display)
{
    (void)display;
    if (xSemaphoreTake(s_pipe.stripe_done, pdMS_TO_TICKS(PPA_TIMEOUT_MS)) != pdTRUE) {
        ++s_pipe.stats.ppa_timeouts;
    }
}

/* ---------------------------------------------------------------------------------------------------- pacing */

/* LVGL's clock, in milliseconds. While the animations move it reads the time of the end of scan they are drawn for,
 * so each frame moves them by exactly one scan, however late the LVGL task woke up. It never runs backwards: an
 * animation started a moment after that end of scan must not see a negative age. */
static uint32_t tick_ms(void)
{
    pipe_t *pipe = &s_pipe;
    uint32_t now = pipe->frame_clock ? pipe->frame_ms : (uint32_t)(esp_timer_get_time() / 1000);
    if ((int32_t)(now - pipe->last_tick) < 0) {
        now = pipe->last_tick;
    }
    pipe->last_tick = now;
    return now;
}

/* An LVGL timer, so it runs in the LVGL task with LVGL locked. */
static void pace(lv_timer_t *timer)
{
    (void)timer;
    pipe_t *pipe = &s_pipe;
    const uint32_t scans = pipe->scans;
    const int64_t now = esp_timer_get_time();
    const bool new_scan = scans != pipe->paced_scan;
    lv_timer_t *refresh = lv_display_get_refr_timer(pipe->display);
    const bool clean = !refresh || refresh->paused;  /* LVGL pauses it while nothing is invalid */
    if (!new_scan && now - pipe->paced_at_us < PACE_FALLBACK_MS * 1000) {
        if (clean) {
            sync_ahead(pipe);
        }
        return;
    }
    if (new_scan && scans - pipe->paced_scan > 1 && pipe->paced_scan) {
        pipe->stats.scans_missed += scans - pipe->paced_scan - 1;
    }
    if (!new_scan) {
        ++pipe->stats.pace_fallbacks;
    }
    pipe->paced_scan = scans;
    pipe->paced_at_us = now;

    /* 1. The touch, read once a frame just before it is drawn (instead of on a timer of its own). */
    for (lv_indev_t *indev = lv_indev_get_next(NULL); indev; indev = lv_indev_get_next(indev)) {
        lv_timer_t *own = lv_indev_get_read_timer(indev);
        if (own) {
            lv_timer_pause(own);
        }
        lv_indev_read(indev);
    }

    /* 2. Animations, moved to the time of this end of scan. */
    const int64_t scan_at = now - (uint32_t)((uint32_t)now - pipe->scan_at_us);  /* the last scan, in the past */
    pipe->frame_ms = (uint32_t)((new_scan ? scan_at : now) / 1000);
    pipe->frame_clock = true;
    lv_display_send_vsync_event(pipe->display, NULL);
    pipe->frame_clock = false;

    /* 3. Draw what changed, or else use the idle time to bring the back buffer up to date. */
    if (refresh) {
        if (!refresh->paused) {
            lv_display_refr_timer(refresh);
        } else {
            sync_ahead(pipe);
        }
        lv_timer_reset(refresh);  /* its own period is only a fallback: it must not fire between ends of scan */
    }
}

static void pace_start(pipe_t *pipe, lv_display_t *display)
{
    lv_tick_set_cb(tick_ms);
    lv_anim_enable_vsync_mode(true);
    lv_timer_t *refresh = lv_display_get_refr_timer(display);
    if (refresh) {
        lv_timer_set_period(refresh, 1000);
    }
    pipe->pacer = lv_timer_create(pace, PACE_POLL_MS, NULL);
}

/* ----------------------------------------------------------------------------------------------------- start */

esp_err_t frame_pipe_start(esp_lcd_panel_handle_t panel, int32_t panel_w, int32_t panel_h, lv_display_rotation_t rotation,
                           uint32_t stripe_lines, uint32_t buffer_caps, lv_display_t **out)
{
    pipe_t *pipe = &s_pipe;
    memset(pipe, 0, sizeof(*pipe));
    pipe->panel = panel;
    pipe->fb_w = panel_w;
    pipe->fb_h = panel_h;
    pipe->fb_bytes = (size_t)panel_w * (size_t)panel_h * sizeof(uint16_t);
    pipe->changed_n = -1;  /* the back buffer starts out blank: the first frame brings all of it up to date */
    pipe->back = 1;        /* the DPI driver shows the first frame buffer from the start */

    void *fb0 = NULL, *fb1 = NULL;
    ESP_RETURN_ON_ERROR(esp_lcd_dpi_panel_get_frame_buffer(panel, 2, &fb0, &fb1), TAG, "no frame buffers");
    pipe->fb[0] = fb0;
    pipe->fb[1] = fb1;

    pipe->stripe_done = xSemaphoreCreateBinary();
    pipe->scan_done = xSemaphoreCreateBinary();
    ESP_RETURN_ON_FALSE(pipe->stripe_done && pipe->scan_done, ESP_ERR_NO_MEM, TAG, "no semaphores");

    const ppa_client_config_t ppa_config = {
        .oper_type = PPA_OPERATION_SRM,
        .max_pending_trans_num = 2,  /* one stripe in flight; the spare covers its recycling */
        /* 64-byte bursts, not the default 128: the panel's scan reads PSRAM all the time, and long PPA bursts can
         * starve it into an underrun (a flickering line). Costs no measurable PPA speed (lvgl/lvgl#9590). */
        .data_burst_length = PPA_DATA_BURST_LENGTH_64,
    };
    ESP_RETURN_ON_ERROR(ppa_register_client(&ppa_config, &pipe->ppa), TAG, "PPA not available");
    const ppa_event_callbacks_t ppa_callbacks = {.on_trans_done = on_stripe_done};
    ESP_RETURN_ON_ERROR(ppa_client_register_event_callbacks(pipe->ppa, &ppa_callbacks), TAG, "PPA callback not set");

    const esp_lcd_dpi_panel_event_callbacks_t panel_callbacks = {.on_frame_buf_complete = on_scan_done};
    ESP_RETURN_ON_ERROR(esp_lcd_dpi_panel_register_event_callbacks(panel, &panel_callbacks, pipe), TAG,
                        "panel callback not set");

    /* Landscape stripes, full width. RGB565: two bytes a pixel. Taller stripes mean fewer passes over the widgets per
     * frame (LVGL walks the whole tree for each stripe) and, drawn turned, longer rows in the frame buffer: a 64-line
     * stripe lands as rows of 128 bytes, one PSRAM cache line, where a 32-line one writes half lines. They are tried
     * in internal RAM from `stripe_lines` down to 32 lines, keeping INTERNAL_RESERVE free above 32; else PSRAM at 32 lines. */
    const int32_t screen_w = (rotation == LV_DISPLAY_ROTATION_90 || rotation == LV_DISPLAY_ROTATION_270) ? panel_h : panel_w;
    const bool want_internal = (buffer_caps & MALLOC_CAP_SPIRAM) == 0;
    void *first = NULL, *second = NULL;
    bool internal = false;
    size_t buffer_bytes = 0;
    for (int32_t lines = (int32_t)stripe_lines; want_internal && lines > 0 && (lines == (int32_t)stripe_lines || lines >= MIN_STRIPE_LINES);
         lines -= 16) {
        buffer_bytes = (size_t)screen_w * lines * sizeof(uint16_t);
        first = heap_caps_aligned_calloc(64, 1, buffer_bytes, buffer_caps);
        second = first ? heap_caps_aligned_calloc(64, 1, buffer_bytes, buffer_caps) : NULL;
        /* The reserve guards the taller stripes only: 32 lines in internal RAM are taken whenever they fit, as
         * before taller stripes, since PSRAM stripes are much slower to draw. */
        if (first && second && (lines <= MIN_STRIPE_LINES || heap_caps_get_free_size(MALLOC_CAP_INTERNAL) >= INTERNAL_RESERVE)) {
            stripe_lines = (uint32_t)lines;
            internal = true;
            break;
        }
        heap_caps_free(first);
        heap_caps_free(second);
        first = second = NULL;
    }
    if (!internal) {
        if (want_internal) {
            ESP_LOGW(TAG, "no room for draw buffers in internal RAM (caps 0x%x); using PSRAM", (unsigned)buffer_caps);
        }
        stripe_lines = MIN_STRIPE_LINES;
        buffer_bytes = (size_t)screen_w * stripe_lines * sizeof(uint16_t);
        first = heap_caps_aligned_calloc(64, 1, buffer_bytes, MALLOC_CAP_SPIRAM);
        second = heap_caps_aligned_calloc(64, 1, buffer_bytes, MALLOC_CAP_SPIRAM);
        ESP_RETURN_ON_FALSE(first && second, ESP_ERR_NO_MEM, TAG, "no memory for draw buffers");
    }

    lv_display_t *display = lv_display_create(panel_w, panel_h);
    ESP_RETURN_ON_FALSE(display, ESP_ERR_NO_MEM, TAG, "LVGL display not created");
    lv_display_set_color_format(display, LV_COLOR_FORMAT_RGB565);
    lv_display_set_buffers(display, first, second, (uint32_t)buffer_bytes, LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(display, flush);
    lv_display_set_flush_wait_cb(display, wait);
    lv_display_set_rotation(display, rotation);
    turned_draw_start(display);
    pipe->display = display;
    pace_start(pipe, display);
    pipe->stats.stripe_lines = stripe_lines;
    pipe->stats.draw_internal = internal;
    ESP_LOGI(TAG, "two frame buffers, %u-line stripes in %s, %s", (unsigned)stripe_lines,
             internal ? "internal RAM" : "PSRAM", turned_draw_on() ? "drawn turned" : "turned by the PPA");
    *out = display;
    return ESP_OK;
}

frame_pipe_stats_t frame_pipe_stats(void)
{
    return s_pipe.stats;
}

void frame_pipe_set_dry_run(bool on)
{
    s_pipe.dry_run = on;
}
