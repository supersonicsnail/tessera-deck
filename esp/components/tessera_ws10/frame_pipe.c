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
#include "esp_private/async_memcpy_dma2d.h"
#if defined(ESP_PLATFORM) && defined(CONFIG_IDF_TARGET_ESP32P4)
#include <stdatomic.h>
#include "esp_cache.h"
#include "esp_private/esp_cache_private.h"
#include "esp_private/dma2d.h"
#include "soc/dma2d_channel.h"
#include "hal/dma2d_types.h"
#include "hal/dma2d_ll.h"
#endif
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "lvgl_private.h"  /* the display's list of invalidated areas, read at the start of each frame */
#include "turned_draw.h"
#include "bsp/esp-bsp.h"  /* bsp_tl_rec: the timeline (FQ_TL) */

static const char *TAG = "frame";

#define MAX_AREAS LV_INV_BUF_SIZE
/* A turned stripe should take well under a millisecond, a scan 16.7 ms. These only stop a stuck PPA or panel from
 * freezing the UI for good. */
#define PPA_TIMEOUT_MS   100
#define SCAN_TIMEOUT_MS  100
/* The pacer looks for a new end of scan on every pass of the LVGL task's loop (which the end of scan wakes, see
 * frame_pipe_set_scan_wake), and draws anyway after PACE_FALLBACK_MS without one. */
#define PACE_POLL_MS      0
#define PACE_FALLBACK_MS  50
/* Rows of the panel copied ahead per step: 64 x 800 pixels, about 4 ms of PPA time from PSRAM (86 ns a pixel,
 * lvgl/lvgl#9590), so a frame that becomes due waits at most that long. */
#define SYNC_STEP_ROWS    64
/* Internal RAM the draw buffers must leave free (the blend tiles, task stacks, drivers and every small allocation the
 * application makes later). Taller stripes are tried first and given up for shorter ones if they would leave less. */
#define INTERNAL_RESERVE  (128 * 1024)
#define MIN_STRIPE_LINES  32
/* Tile columns when the UI gives no cuts: this wide (landscape). */
#define TILE_DEFAULT_W  160
#define TILE_CUTS_MAX   24
/* A frame whose own work fits a scan, and how far into a scan one may still begin. */
#define RECOVER_WORK_US 15000
#define SIT_OUT_US 10000
/* Rows of the background tile the glide fills its gaps from (the box height wide). */
#define GLIDE_TILE_ROWS 64
/* DMA2D bursts for the glide's copies: 128 bytes copy a swipe's 1.6 MB in 11.5 ms, 64 bytes in 17 (FQ_COPY). */
#ifndef GLIDE_DMA2D_BURST
#define GLIDE_DMA2D_BURST 128
#endif
/* Copies the DMA2D queues (its backlog): one more is only issued once one is done, so the driver never refuses one
 * (it logs an error each time it does). */
#define DMA2D_BACKLOG 8
#define DMA2D_SLOTS   (DMA2D_BACKLOG + 2)
/* Frames the trace keeps between two reads (FQ_TRACE): over four seconds at 60 Hz. */
#define TRACE_LEN         256

#if defined(ESP_PLATFORM) && defined(CONFIG_IDF_TARGET_ESP32P4)
typedef struct {
    dma2d_descriptor_t *tx_desc;
    dma2d_descriptor_t *rx_desc;
    dma2d_trans_t *placeholder;
    dma2d_trans_config_t cfg;
    SemaphoreHandle_t done_sem;
    atomic_bool busy;
} fast_dma2d_slot_t;
#endif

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
    SemaphoreHandle_t scan_wake;     /* given at every end of scan, if set (frame_pipe_set_scan_wake) */
    volatile bool swap_pending;      /* a swap was requested and the old front buffer may still be on the glass */
    bool in_frame;                   /* a stripe of the current frame has already been flushed */
    lv_area_t changed[MAX_AREAS];    /* panel areas the frame on the glass changed; the back buffer lacks them */
    int changed_n;                   /* -1: the whole screen */
    lv_area_t drawing[MAX_AREAS + 1];/* panel areas the frame being drawn covers (+1: the glide's box) */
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

    /* The trace (frame_pipe_trace_take; its entries are in PSRAM, s_trace, which the interrupt does not touch). */
    volatile uint32_t trace_head;    /* frames recorded so far; entry head % TRACE_LEN is the next */
    uint32_t trace_read;
    uint32_t frame_start_us;         /* when the frame being drawn started, 0: not started by the pacer */
    uint32_t frame_scan;
    uint64_t frame_px0;
    uint32_t frame_lag_us, frame_wait_us;
    volatile int32_t showing;        /* trace entry of the frame waiting for its swap, -1: none */
    volatile int32_t shown_slot;     /* ... set by the interrupt once it is on the glass, with shown_scan */
    int16_t xcuts[TILE_CUTS_MAX], ycuts[TILE_CUTS_MAX];
    int nx, ny;
    uint32_t buffer_px;              /* pixels a draw buffer holds */

    /* The glide (frame_pipe_set_glide): an area of the screen put together by the PPA from turned pictures. */
    frame_pipe_glide_t glide;
    bool glide_on;
    uint32_t last_work_us;           /* the last frame's drawing, without its wait for the swap */
    uint8_t sat_out;                 /* scans left out in a row, begun too late in them */
    bool glide_due;                  /* this frame puts the glide's box together */
    lv_area_t glide_panel;           /* the box, turned to the panel */
    uint16_t *glide_tile;            /* GLIDE_TILE_ROWS x fb_w pixels of the background, PSRAM */
    uint16_t glide_tile_bg;
    int32_t glide_tile_h;            /* the row length the tile was filled for (0: not yet) */
#if defined(ESP_PLATFORM) && defined(CONFIG_IDF_TARGET_ESP32P4)
    dma2d_pool_handle_t dma2d_pool;
    size_t desc_sync_size;
    bool dma2d_check_align;
    fast_dma2d_slot_t dma2d_slots[DMA2D_SLOTS];
#else
    async_memcpy_dma2d_handle_t dma2d;
#endif
    SemaphoreHandle_t glide_done;
    int glide_pending;               /* copies issued and not yet waited for */
    volatile uint32_t shown_scan;
} pipe_t;

static pipe_t s_pipe;
EXT_RAM_BSS_ATTR static frame_pipe_trace_t s_trace[TRACE_LEN];

/* The end of scan that put the last swapped frame on the glass, into its trace entry. */
static void trace_note_shown(pipe_t *pipe)
{
    const int32_t slot = pipe->shown_slot;
    if (slot >= 0) {
        s_trace[slot].shown_scan = pipe->shown_scan;
        pipe->shown_slot = -1;
    }
}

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
    BaseType_t woken = pdFALSE;
    if (pipe->scan_wake) {
        xSemaphoreGiveFromISR(pipe->scan_wake, &woken);
    }
    if (!pipe->swap_pending) {
        return woken == pdTRUE;
    }
    pipe->swap_pending = false;
    if (pipe->showing >= 0) {
        pipe->shown_scan = pipe->scans;
        pipe->shown_slot = pipe->showing;
        pipe->showing = -1;
    }
    xSemaphoreGiveFromISR(pipe->scan_done, &woken);
    return woken == pdTRUE;
}

/* --------------------------------------------------------------------------------------------------- helpers */

static void glide_wait(pipe_t *pipe, int n);
static void cull_restore_all(void);
static bool pipe_has_dma2d(const pipe_t *pipe);
static esp_err_t dma2d_copy_2d(pipe_t *pipe, const void *src, uint32_t src_stride, uint32_t src_h,
                               uint32_t src_x, uint32_t src_y, void *dst, uint32_t dst_stride, uint32_t dst_h,
                               uint32_t dst_x, uint32_t dst_y, uint32_t copy_w, uint32_t copy_h,
                               bool sync_src, SemaphoreHandle_t done_sem);

/* Copy one panel area from the front buffer into the back buffer: by the DMA2D (about twice the PPA's speed, FQ_COPY),
 * not waited for (end_frame waits, or the caller), or else by the PPA. */
static void copy_from_front(pipe_t *pipe, const lv_area_t *area)
{
    if (pipe_has_dma2d(pipe)) {
        esp_err_t err;
        if (pipe->glide_pending >= DMA2D_BACKLOG) {
            glide_wait(pipe, 1);
        }
        while ((err = dma2d_copy_2d(pipe, pipe->fb[!pipe->back], (uint32_t)pipe->fb_w, (uint32_t)pipe->fb_h,
                                    (uint32_t)area->x1, (uint32_t)area->y1,
                                    pipe->fb[pipe->back], (uint32_t)pipe->fb_w, (uint32_t)pipe->fb_h,
                                    (uint32_t)area->x1, (uint32_t)area->y1,
                                    (uint32_t)lv_area_get_width(area), (uint32_t)lv_area_get_height(area),
                                    false, pipe->glide_done)) == ESP_ERR_INVALID_STATE) {
            glide_wait(pipe, 1);
        }
        if (err == ESP_OK) {
            ++pipe->glide_pending;
            pipe->stats.synced_px += (uint64_t)lv_area_get_size(area);
            return;
        }
    }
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
    glide_wait(pipe, -1);  /* done before anything else may draw there */
    pipe->stats.synced_ahead_px += (uint64_t)lv_area_get_size(&step);
    if (step.y2 == owed->y2) {
        --pipe->changed_n;
    } else {
        owed->y1 = step.y2 + 1;
    }
}

/* ------------------------------------------------------------------------------------------------------ glide */

/* Waits for `n` of the glide's copies (all of them: -1). */
static void glide_wait(pipe_t *pipe, int n)
{
    for (; pipe->glide_pending > 0 && n != 0; --n) {
        if (xSemaphoreTake(pipe->glide_done, pdMS_TO_TICKS(PPA_TIMEOUT_MS)) != pdTRUE) {
            ++pipe->stats.ppa_timeouts;
            pipe->glide_pending = 0;
            return;
        }
        --pipe->glide_pending;
    }
}

#if defined(ESP_PLATFORM) && defined(CONFIG_IDF_TARGET_ESP32P4)
static bool pipe_has_dma2d(const pipe_t *pipe)
{
    return pipe->dma2d_pool != NULL;
}

static IRAM_ATTR bool fast_dma2d_eof_cb(dma2d_channel_handle_t chan, dma2d_event_data_t *event, void *arg)
{
    (void)chan;
    (void)event;
    fast_dma2d_slot_t *slot = (fast_dma2d_slot_t *)arg;
    SemaphoreHandle_t sem = slot->done_sem;
    atomic_store_explicit(&slot->busy, false, memory_order_release);
    BaseType_t woken = pdFALSE;
    if (sem) {
        xSemaphoreGiveFromISR(sem, &woken);
    }
    return woken == pdTRUE;
}

static IRAM_ATTR bool fast_dma2d_on_picked(uint32_t num_chans, const dma2d_trans_channel_info_t *chans, void *arg)
{
    fast_dma2d_slot_t *slot = (fast_dma2d_slot_t *)arg;
    dma2d_channel_handle_t tx = NULL, rx = NULL;
    for (uint32_t i = 0; i < num_chans; ++i) {
        if (chans[i].dir == DMA2D_CHANNEL_DIRECTION_TX) {
            tx = chans[i].chan;
        } else {
            rx = chans[i].chan;
        }
    }
    dma2d_trigger_t trig = {.periph = DMA2D_TRIG_PERIPH_M2M, .periph_sel_id = SOC_DMA2D_TRIG_PERIPH_M2M_TX};
    dma2d_connect(tx, &trig);
    trig.periph_sel_id = SOC_DMA2D_TRIG_PERIPH_M2M_RX;
    dma2d_connect(rx, &trig);
    const dma2d_transfer_ability_t ability = {
        .desc_burst_en = true,
        .data_burst_length = GLIDE_DMA2D_BURST,
        .access_ext_mem = true,
        .mb_size = DMA2D_MACRO_BLOCK_SIZE_NONE,
    };
    dma2d_set_transfer_ability(tx, &ability);
    dma2d_set_transfer_ability(rx, &ability);
    const dma2d_csc_config_t tx_csc = {
        .tx_csc_option = DMA2D_CSC_TX_NONE,
        .pre_scramble = DMA2D_SCRAMBLE_ORDER_BYTE2_1_0,
        .post_scramble = DMA2D_SCRAMBLE_ORDER_BYTE2_1_0,
    };
    const dma2d_csc_config_t rx_csc = {
        .rx_csc_option = DMA2D_CSC_RX_NONE,
        .pre_scramble = DMA2D_SCRAMBLE_ORDER_BYTE2_1_0,
        .post_scramble = DMA2D_SCRAMBLE_ORDER_BYTE2_1_0,
    };
    dma2d_configure_color_space_conversion(tx, &tx_csc);
    dma2d_configure_color_space_conversion(rx, &rx_csc);
    dma2d_rx_event_callbacks_t cbs = {.on_recv_eof = fast_dma2d_eof_cb};
    dma2d_register_rx_event_callbacks(rx, &cbs, slot);
    dma2d_set_desc_addr(rx, (intptr_t)slot->rx_desc);
    dma2d_set_desc_addr(tx, (intptr_t)slot->tx_desc);
    dma2d_start(rx);
    dma2d_start(tx);
    return false;
}

static void fast_dma2d_fill_desc(dma2d_descriptor_t *desc, void *buf, uint32_t pic_w, uint32_t pic_h,
                                 uint32_t win_w, uint32_t win_h, uint32_t x, uint32_t y)
{
    memset(desc, 0, sizeof(*desc));
    desc->owner = DMA2D_DESCRIPTOR_BUFFER_OWNER_DMA;
    desc->suc_eof = 1;
    desc->dma2d_en = 1;
    desc->ha_length = pic_w;
    desc->va_size = pic_h;
    desc->hb_length = win_w;
    desc->vb_size = win_h;
    desc->x = x;
    desc->y = y;
    desc->pbyte = DMA2D_DESCRIPTOR_PBYTE_2B0_PER_PIXEL;
    desc->mode = DMA2D_DESCRIPTOR_BLOCK_RW_MODE_SINGLE;
    desc->buffer = buf;
    desc->next = NULL;
}

/* Direct DMA2D 2D copy into fb[back]: unlike esp_async_memcpy_dma2d, never walks the CPU cache for fb[back] (the CPU
 * never reads or writes the frame buffers), and skips source cache writeback for fb[front]. Cuts ~38x 256 KB
 * redundant cache syncs per full redraw (~2 ms). */
static esp_err_t dma2d_copy_2d(pipe_t *pipe, const void *src, uint32_t src_stride, uint32_t src_h,
                               uint32_t src_x, uint32_t src_y, void *dst, uint32_t dst_stride, uint32_t dst_h,
                               uint32_t dst_x, uint32_t dst_y, uint32_t copy_w, uint32_t copy_h,
                               bool sync_src, SemaphoreHandle_t done_sem)
{
    if (!pipe->dma2d_pool || !src || !dst || !copy_w || !copy_h) {
        return ESP_ERR_INVALID_ARG;
    }
    if (pipe->dma2d_check_align &&
        (!dma2d_check_transaction_alignment_constraint(src, src_stride, copy_w, src_x, 16) ||
         !dma2d_check_transaction_alignment_constraint(dst, dst_stride, copy_w, dst_x, 16))) {
        return ESP_ERR_INVALID_ARG;
    }
    fast_dma2d_slot_t *slot = NULL;
    for (int i = 0; i < DMA2D_SLOTS; ++i) {
        bool expected = false;
        if (atomic_compare_exchange_strong_explicit(&pipe->dma2d_slots[i].busy, &expected, true,
                                                    memory_order_acquire, memory_order_relaxed)) {
            slot = &pipe->dma2d_slots[i];
            break;
        }
    }
    if (!slot) {
        return ESP_ERR_INVALID_STATE;
    }
    slot->done_sem = done_sem;
    fast_dma2d_fill_desc(slot->tx_desc, (void *)src, src_stride, src_h, copy_w, copy_h, src_x, src_y);
    fast_dma2d_fill_desc(slot->rx_desc, dst, dst_stride, dst_h, copy_w, copy_h, dst_x, dst_y);

    if (sync_src) {
        const size_t start = ((size_t)src_y * src_stride + src_x) * sizeof(uint16_t);
        const size_t end = (((size_t)(src_y + copy_h - 1) * src_stride + src_x + copy_w)) * sizeof(uint16_t);
        void *addr = (uint8_t *)src + start;
        if (esp_cache_get_line_size_by_addr(addr) > 0) {
            esp_cache_msync(addr, end - start, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
        }
    }
    if (esp_cache_get_line_size_by_addr(slot->tx_desc) > 0) {
        esp_cache_msync(slot->tx_desc, pipe->desc_sync_size,
                        ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_INVALIDATE);
        esp_cache_msync(slot->rx_desc, pipe->desc_sync_size,
                        ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_INVALIDATE);
    }

    const esp_err_t err = dma2d_enqueue(pipe->dma2d_pool, &slot->cfg, slot->placeholder);
    if (err != ESP_OK) {
        atomic_store_explicit(&slot->busy, false, memory_order_release);
    }
    return err;
}
#else
static bool pipe_has_dma2d(const pipe_t *pipe)
{
    return pipe->dma2d != NULL;
}

/* Copies by the DMA2D finished (its interrupt): one give each. */
static IRAM_ATTR bool on_glide_copied(async_memcpy_dma2d_handle_t mcp, async_memcpy_dma2d_event_data_t *event, void *arg)
{
    (void)mcp;
    (void)event;
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(((pipe_t *)arg)->glide_done, &woken);
    return woken == pdTRUE;
}

static IRAM_ATTR bool on_stripe_dma2d_done(async_memcpy_dma2d_handle_t mcp, async_memcpy_dma2d_event_data_t *event, void *arg)
{
    (void)mcp;
    (void)event;
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(((pipe_t *)arg)->stripe_done, &woken);
    return woken == pdTRUE;
}

static esp_err_t dma2d_copy_2d(pipe_t *pipe, const void *src, uint32_t src_stride, uint32_t src_h,
                               uint32_t src_x, uint32_t src_y, void *dst, uint32_t dst_stride, uint32_t dst_h,
                               uint32_t dst_x, uint32_t dst_y, uint32_t copy_w, uint32_t copy_h,
                               bool sync_src, SemaphoreHandle_t done_sem)
{
    (void)sync_src;
    const async_memcpy_dma2d_trans_desc_t copy = {
        .src_buffer = src, .src_stride = src_stride, .src_height = src_h, .src_x = src_x, .src_y = src_y,
        .dst_buffer = dst, .dst_stride = dst_stride, .dst_height = dst_h, .dst_x = dst_x, .dst_y = dst_y,
        .copy_width = copy_w, .copy_height = copy_h,
        .pixel_format = ESP_COLOR_FOURCC_RGB16,
    };
    return esp_async_memcpy_dma2d(pipe->dma2d, &copy,
                                  done_sem == pipe->stripe_done ? on_stripe_dma2d_done : on_glide_copied, pipe);
}
#endif

/* One DMA2D copy into the back buffer at panel (x, y): rows `row`.. of `src` (pixels `stride` a row, `height` rows),
 * whole rows of it. Not waited for: end_frame does, before the swap. */
static void glide_copy(pipe_t *pipe, const void *src, int32_t stride, int32_t height, int32_t row, int32_t rows,
                       int32_t x, int32_t y)
{
    esp_err_t err;
    if (pipe->glide_pending >= DMA2D_BACKLOG) {
        glide_wait(pipe, 1);  /* the queue is full: one done makes room */
    }
    /* A fixed bottom row crops the moving rectangle, not the cached page's stride.
     * At 270 degrees the landscape top is at the far end of each source row. */
    const int32_t width = lv_area_get_height(&pipe->glide.box);
    const int32_t start = lv_display_get_rotation(pipe->display) == LV_DISPLAY_ROTATION_270 ? stride - width : 0;
    while ((err = dma2d_copy_2d(pipe, src, (uint32_t)stride, (uint32_t)height, (uint32_t)start, (uint32_t)row,
                                pipe->fb[pipe->back], (uint32_t)pipe->fb_w, (uint32_t)pipe->fb_h,
                                (uint32_t)x, (uint32_t)y, (uint32_t)width, (uint32_t)rows,
                                true, pipe->glide_done)) == ESP_ERR_INVALID_STATE) {
        glide_wait(pipe, 1);
    }
    if (err != ESP_OK) {
        ++pipe->stats.ppa_errors;
        return;
    }
    ++pipe->glide_pending;
    pipe->stats.glide_px += (uint64_t)width * (uint64_t)rows;
}

/* Landscape columns x1..x2 of the box: the first panel row they take (they take the rows after it too). */
static int32_t glide_row(const pipe_t *pipe, int32_t x1, int32_t x2)
{
    lv_area_t a = {x1, pipe->glide.box.y1, x2, pipe->glide.box.y2};
    lv_display_rotate_area(pipe->display, &a);
    return a.y1;
}

/* Landscape columns x1..x2 of the box in the background colour, from a tile of it. */
static void glide_fill(pipe_t *pipe, int32_t x1, int32_t x2)
{
    if (x1 > x2) {
        return;
    }
    const int32_t h = lv_area_get_height(&pipe->glide.box);
    if (pipe->glide_tile_bg != pipe->glide.bg || pipe->glide_tile_h != h) {
        for (int32_t i = 0; i < h * GLIDE_TILE_ROWS; ++i) {
            pipe->glide_tile[i] = pipe->glide.bg;
        }
        /* (the DMA2D copy writes its source back from the cache itself) */
        pipe->glide_tile_bg = pipe->glide.bg;
        pipe->glide_tile_h = h;
    }
    int32_t y = glide_row(pipe, x1, x2);
    for (int32_t left = x2 - x1 + 1; left > 0; left -= GLIDE_TILE_ROWS) {
        const int32_t rows = LV_MIN(left, GLIDE_TILE_ROWS);
        glide_copy(pipe, pipe->glide_tile, h, GLIDE_TILE_ROWS, 0, rows, pipe->glide_panel.x1, y);
        y += rows;
    }
}

/* The box into the back buffer: the parts of the pictures inside it, the background between and beside them. */
static void glide_compose(pipe_t *pipe)
{
    const frame_pipe_glide_t *g = &pipe->glide;
    /* A turned picture holds its columns (landscape x) as rows of panel pixels, in the panel's order: rotation 90
     * puts the last column first (turned_draw.c). So a run of columns is a run of rows, one 2D copy. */
    const bool last_first = lv_display_get_rotation(pipe->display) == LV_DISPLAY_ROTATION_90;
    int32_t open_from = g->box.x1;  /* left to right, as the UI's own drawing of it */
    for (int i = 0; i < g->n; ++i) {
        const frame_pipe_glide_pic_t *pic = &g->pic[i];
        const int32_t x1 = LV_MAX(pic->x, g->box.x1), x2 = LV_MIN(pic->x + pic->w - 1, g->box.x2);
        if (x1 > x2) {
            continue;
        }
        glide_fill(pipe, open_from, x1 - 1);
        const int32_t c1 = x1 - pic->x, c2 = x2 - pic->x;
        glide_copy(pipe, pic->data, pic->h, pic->w, last_first ? pic->w - 1 - c2 : c1, c2 - c1 + 1,
                   pipe->glide_panel.x1, glide_row(pipe, x1, x2));
        open_from = x2 + 1;
    }
    glide_fill(pipe, open_from, g->box.x2);
    ++pipe->stats.glide_frames;
}

/* Whether anything is drawn over the glide's object inside its box: later siblings of it and of every parent, and the
 * top and system layers. Then LVGL draws it all as usual. */
static bool glide_covered(const pipe_t *pipe)
{
    const lv_area_t *box = &pipe->glide.box;
    for (lv_obj_t *obj = pipe->glide.under; obj && lv_obj_get_parent(obj); obj = lv_obj_get_parent(obj)) {
        lv_obj_t *parent = lv_obj_get_parent(obj);
        const uint32_t n = lv_obj_get_child_count(parent);
        for (uint32_t i = (uint32_t)lv_obj_get_index(obj) + 1; i < n; ++i) {
            lv_obj_t *above = lv_obj_get_child(parent, (int32_t)i);
            lv_area_t at;
            lv_obj_get_coords(above, &at);
            if (!lv_obj_is_hidden(above) && lv_area_is_on(&at, box)) {
                return true;
            }
        }
    }
    lv_obj_t *layers[2] = {lv_display_get_layer_top(pipe->display), lv_display_get_layer_sys(pipe->display)};
    for (int l = 0; l < 2; ++l) {
        for (uint32_t i = 0; layers[l] && i < lv_obj_get_child_count(layers[l]); ++i) {
            lv_obj_t *above = lv_obj_get_child(layers[l], (int32_t)i);
            lv_area_t at;
            lv_obj_get_coords(above, &at);
            if (!lv_obj_is_hidden(above) && lv_area_is_on(&at, box)) {
                return true;
            }
        }
    }
    return false;
}

/* Takes the glide's box out of what LVGL draws this frame. False (nothing changed) when no area reaches it, the result
 * would not fit LVGL's list, or something is drawn over it. */
static bool glide_take(pipe_t *pipe, lv_display_t *display)
{
    if (!pipe->glide_on || pipe->dry_run || !pipe->glide_tile || !pipe_has_dma2d(pipe) ||
        !lv_obj_is_visible(pipe->glide.under) ||
        lv_obj_get_screen(pipe->glide.under) != lv_display_get_screen_active(display)) {
        return false;
    }
    const lv_area_t *box = &pipe->glide.box;
    lv_area_t out[LV_INV_BUF_SIZE];
    int n = 0;
    bool hit = false;
    for (uint32_t i = 0; i < display->inv_p; ++i) {
        if (display->inv_area_joined[i]) {
            continue;
        }
        lv_area_t parts[4];
        const int8_t c = lv_area_diff(parts, &display->inv_areas[i], box);
        if (c < 0) {
            if (n == LV_INV_BUF_SIZE) {
                return false;
            }
            out[n++] = display->inv_areas[i];
            continue;
        }
        hit = true;
        for (int k = 0; k < c; ++k) {
            if (n == LV_INV_BUF_SIZE) {
                return false;
            }
            out[n++] = parts[k];
        }
    }
    if (!hit || glide_covered(pipe)) {
        return false;
    }
    memcpy(display->inv_areas, out, sizeof(lv_area_t) * (size_t)n);
    memset(display->inv_area_joined, 0, sizeof(display->inv_area_joined));
    display->inv_p = (uint16_t)n;
    pipe->glide_panel = *box;
    lv_display_rotate_area(display, &pipe->glide_panel);
    return true;
}

/* The first stripe of a frame: wait until the back buffer is off the glass, then bring it up to date. */
static void begin_frame(pipe_t *pipe, lv_display_t *display)
{
    bsp_tl_rec("begin_frame", 1);
    if (!pipe->frame_start_us) {  /* drawn outside the pacer (lv_refr_now) */
        pipe->frame_start_us = (uint32_t)esp_timer_get_time();
        pipe->frame_scan = pipe->scans;
    }
    pipe->frame_px0 = pipe->stats.flushed_px;
    if (!pipe->swap_pending) {
        xSemaphoreTake(pipe->scan_done, 0);  /* the end of scan came before this check: nothing to wait for */
    } else {
        const int64_t started = esp_timer_get_time();
        if (xSemaphoreTake(pipe->scan_done, pdMS_TO_TICKS(SCAN_TIMEOUT_MS)) != pdTRUE) {
            pipe->swap_pending = false;  /* the panel stopped: draw on rather than freeze */
            ++pipe->stats.scan_timeouts;
        }
        pipe->frame_wait_us = (uint32_t)(esp_timer_get_time() - started);
        pipe->stats.scan_wait_us += pipe->frame_wait_us;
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
    if (pipe->glide_due) {
        pipe->drawing[pipe->drawing_n++] = pipe->glide_panel;
    }

    if (pipe->changed_n < 0) {
        const lv_area_t whole = {0, 0, pipe->fb_w - 1, pipe->fb_h - 1};
        pipe->changed[0] = whole;
        pipe->changed_n = 1;
    }
    /* What the last frame changed and this one does not draw again: each changed area less every area drawn now
     * (a whole screen drawn in tiles covers it all, though no one tile does). */
    for (int i = 0; i < pipe->changed_n; ++i) {
        lv_area_t todo[16];
        int n = 0;
        todo[n++] = pipe->changed[i];
        for (int j = 0; j < pipe->drawing_n && n > 0; ++j) {
            lv_area_t next[16];
            int m = 0;
            bool spill = false;
            for (int k = 0; k < n; ++k) {
                lv_area_t parts[4];
                const int8_t c = lv_area_diff(parts, &todo[k], &pipe->drawing[j]);
                if (c < 0) {  /* no overlap */
                    if (m < 16) next[m++] = todo[k]; else spill = true;
                    continue;
                }
                for (int p = 0; p < c; ++p) {
                    if (m < 16) next[m++] = parts[p]; else spill = true;
                }
            }
            if (spill) {  /* too many pieces to follow: copy the changed area whole */
                n = 1;
                todo[0] = pipe->changed[i];
                break;
            }
            memcpy(todo, next, sizeof(lv_area_t) * (size_t)m);
            n = m;
        }
        for (int k = 0; k < n; ++k) {
            copy_from_front(pipe, &todo[k]);
        }
    }
    pipe->changed_n = 0;
    if (pipe->glide_due) {
        glide_compose(pipe);
    }
    bsp_tl_rec("begin_frame", 0);
}

/* After the last stripe: show the back buffer from the next scan on. */
static void end_frame(pipe_t *pipe)
{
    bsp_tl_rec("end_frame", 1);
    glide_wait(pipe, -1);  /* the glide's copies are in place */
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
    trace_note_shown(pipe);
    const uint32_t slot = pipe->trace_head % TRACE_LEN;
    frame_pipe_trace_t *entry = &s_trace[slot];
    entry->start_us = pipe->frame_start_us;
    entry->took_us = (uint32_t)esp_timer_get_time() - pipe->frame_start_us;
    pipe->last_work_us = entry->took_us - LV_MIN(entry->took_us, pipe->frame_wait_us);
    entry->paced_scan = pipe->frame_scan;
    entry->shown_scan = 0;
    entry->px = (uint32_t)(pipe->stats.flushed_px - pipe->frame_px0);
    entry->lag_us = (uint16_t)LV_MIN(pipe->frame_lag_us, 65535u);
    entry->wait_us = (uint16_t)LV_MIN(pipe->frame_wait_us, 65535u);
    pipe->frame_lag_us = pipe->frame_wait_us = 0;
    pipe->frame_start_us = 0;
    pipe->showing = -1;
    bsp_tl_rec("draw_bitmap", 1);
    esp_lcd_panel_draw_bitmap(pipe->panel, 0, top, pipe->fb_w, bottom, pipe->fb[pipe->back]);
    bsp_tl_rec("draw_bitmap", 0);
    /* No swap is pending here, so a signal still in the semaphore is stale: an end of scan that raced a timed-out wait in
     * begin_frame. Left in, it would let the next begin_frame draw into the buffer still on the glass (a torn frame). */
    xSemaphoreTake(pipe->scan_done, 0);
    /* Set after the call: an end of scan between the two then costs one extra refresh of waiting, never a torn frame. */
    pipe->showing = (int32_t)slot;
    pipe->swap_pending = true;
    pipe->trace_head = pipe->trace_head + 1;

    if (pipe->drawing_n > MAX_AREAS) {  /* the glide's box on top of LVGL's own limit: fold it into the last */
        lv_area_join(&pipe->drawing[MAX_AREAS - 1], &pipe->drawing[MAX_AREAS - 1], &pipe->drawing[MAX_AREAS]);
        pipe->drawing_n = MAX_AREAS;
    }
    memcpy(pipe->changed, pipe->drawing, sizeof(lv_area_t) * (size_t)pipe->drawing_n);
    pipe->changed_n = pipe->drawing_n;
    pipe->glide_due = false;
    pipe->back = !pipe->back;
    pipe->in_frame = false;
    ++pipe->stats.frames;
    cull_restore_all();  /* in case a parent's children were never walked to the end */
    bsp_tl_rec("end_frame", 0);
}

/* ------------------------------------------------------------------------------------------------------ tiles */

/* Each invalidated area cut at the tile cuts (sorted landscape x and y where a tile may start), so a refresh walks
 * the widgets once per tile and each tile holds whole widgets. LVGL then draws them one after the other. */
static void cut_into_tiles(pipe_t *pipe, lv_display_t *display)
{
    if (pipe->nx == 0 && pipe->ny == 0) {
        return;
    }
    lv_area_t in[LV_INV_BUF_SIZE];
    int n = 0;
    for (uint32_t i = 0; i < display->inv_p; ++i) {
        if (!display->inv_area_joined[i]) {
            in[n++] = display->inv_areas[i];
        }
    }
    /* Cut at every line that crosses an area... */
    enum { MAX_TILES = 128 };
    EXT_RAM_BSS_ATTR static lv_area_t tiles[MAX_TILES];
    int out = 0;
    for (int i = 0; i < n; ++i) {
        const lv_area_t *a = &in[i];
        for (int32_t x1 = a->x1; x1 <= a->x2;) {
            int32_t x2 = a->x2;
            for (int k = 0; k < pipe->nx; ++k) {
                if (pipe->xcuts[k] > x1 && pipe->xcuts[k] <= x2) {
                    x2 = pipe->xcuts[k] - 1;
                    break;
                }
            }
            for (int32_t y1 = a->y1; y1 <= a->y2;) {
                int32_t y2 = a->y2;
                for (int k = 0; k < pipe->ny; ++k) {
                    if (pipe->ycuts[k] > y1 && pipe->ycuts[k] <= y2) {
                        y2 = pipe->ycuts[k] - 1;
                        break;
                    }
                }
                if (out == MAX_TILES) {
                    return;  /* drawn as LVGL had them */
                }
                tiles[out++] = (lv_area_t){x1, y1, x2, y2};
                y1 = y2 + 1;
            }
            x1 = x2 + 1;
        }
    }
    /* ...then join tiles stacked in one column while they still fit a draw buffer whole (a narrow column, the rail,
     * needs few), then join side-by-side equal-height tiles (e.g. the header row across key columns), and as a last
     * resort any stacked pair, until LVGL can keep them all. */
    for (int i = 0; i + 1 < out;) {
        lv_area_t *a = &tiles[i], *b = &tiles[i + 1];
        const bool stacked = a->x1 == b->x1 && a->x2 == b->x2 && a->y2 + 1 == b->y1;
        const int32_t px = lv_area_get_width(a) * (lv_area_get_height(a) + lv_area_get_height(b));
        if (stacked && px <= (int32_t)pipe->buffer_px) {
            a->y2 = b->y2;
            memmove(b, b + 1, sizeof(lv_area_t) * (size_t)(out - i - 2));
            --out;
        } else {
            ++i;
        }
    }
    for (int i = 0; i < out; ++i) {
        for (int j = i + 1; j < out;) {
            lv_area_t *a = &tiles[i], *b = &tiles[j];
            const bool beside = a->y1 == b->y1 && a->y2 == b->y2 && a->x2 + 1 == b->x1;
            const int32_t px = (lv_area_get_width(a) + lv_area_get_width(b)) * lv_area_get_height(a);
            if (beside && px <= (int32_t)pipe->buffer_px) {
                a->x2 = b->x2;
                memmove(b, b + 1, sizeof(lv_area_t) * (size_t)(out - j - 1));
                --out;
            } else {
                ++j;
            }
        }
    }
    for (int i = 0; i + 1 < out && out > LV_INV_BUF_SIZE;) {
        lv_area_t *a = &tiles[i], *b = &tiles[i + 1];
        if (a->x1 == b->x1 && a->x2 == b->x2 && a->y2 + 1 == b->y1) {
            a->y2 = b->y2;
            memmove(b, b + 1, sizeof(lv_area_t) * (size_t)(out - i - 2));
            --out;
        } else {
            ++i;
        }
    }
    if (out > LV_INV_BUF_SIZE) {
        return;
    }
    memcpy(display->inv_areas, tiles, sizeof(lv_area_t) * (size_t)out);
    memset(display->inv_area_joined, 0, sizeof(display->inv_area_joined));
    display->inv_p = (uint16_t)out;
}

/* Before LVGL draws anything of a frame: the glide's box taken out, the rest cut into tiles, and the glide's copies
 * begun. A frame with nothing else to draw is the glide alone: LVGL then flushes nothing, so it is shown here. */
#if defined(ESP_PLATFORM) && defined(CONFIG_IDF_TARGET_ESP32P4)
/* Lock-free 32-slot slab for transient per-frame LVGL allocations (lv_draw_task_t + draw descriptors + glyph scratch
 * buffers). Only active between LV_EVENT_RENDER_START and LV_EVENT_RENDER_READY so persistent widgets never occupy it;
 * eliminates ~300 multi_heap_malloc/free spinlock acquisitions per frame across both cores. */
#define SLAB_SLOTS 32
#define SLAB_BYTES 320
static uint8_t s_slab_mem[SLAB_SLOTS * SLAB_BYTES] __attribute__((aligned(64)));
static _Atomic uint32_t s_slab_used;
static _Atomic bool s_slab_on;

extern void *__real_lv_malloc_core(size_t size);
extern void __real_lv_free_core(void *p);
extern void *__real_lv_realloc_core(void *p, size_t new_size);

static inline bool slab_owns(const void *p)
{
    const uintptr_t addr = (uintptr_t)p, base = (uintptr_t)s_slab_mem;
    return addr >= base && addr < base + sizeof(s_slab_mem);
}

IRAM_ATTR void *__wrap_lv_malloc_core(size_t size)
{
    if (size <= SLAB_BYTES && atomic_load_explicit(&s_slab_on, memory_order_relaxed)) {
        uint32_t used = atomic_load_explicit(&s_slab_used, memory_order_relaxed);
        while (used != 0xFFFFFFFFu) {
            const uint32_t idx = (uint32_t)__builtin_ctz(~used);
            const uint32_t next = used | (1u << idx);
            if (atomic_compare_exchange_weak_explicit(&s_slab_used, &used, next,
                                                      memory_order_acquire, memory_order_relaxed)) {
                return s_slab_mem + (size_t)idx * SLAB_BYTES;
            }
        }
    }
    return __real_lv_malloc_core(size);
}

IRAM_ATTR void __wrap_lv_free_core(void *p)
{
    if (slab_owns(p)) {
        const uint32_t idx = (uint32_t)(((uintptr_t)p - (uintptr_t)s_slab_mem) / SLAB_BYTES);
        atomic_fetch_and_explicit(&s_slab_used, ~(1u << idx), memory_order_release);
        return;
    }
    __real_lv_free_core(p);
}

void *__wrap_lv_realloc_core(void *p, size_t new_size)
{
    if (slab_owns(p)) {
        if (new_size <= SLAB_BYTES) {
            return p;
        }
        void *np = __real_lv_malloc_core(new_size);
        if (np) {
            memcpy(np, p, SLAB_BYTES);
            __wrap_lv_free_core(p);
        }
        return np;
    }
    return __real_lv_realloc_core(p, new_size);
}

static void render_ready(lv_event_t *event)
{
    (void)event;
    atomic_store_explicit(&s_slab_on, false, memory_order_relaxed);
}
#endif

static void render_start(lv_event_t *event)
{
    pipe_t *pipe = &s_pipe;
    lv_display_t *display = lv_event_get_target(event);
#if defined(ESP_PLATFORM) && defined(CONFIG_IDF_TARGET_ESP32P4)
    atomic_store_explicit(&s_slab_on, true, memory_order_relaxed);
#endif
    cull_restore_all();
    pipe->glide_due = glide_take(pipe, display);
    if (pipe->glide.once) {  /* a picture for one frame: this one, whether it could be used or not */
        pipe->glide_on = false;
        pipe->glide.once = false;
    }
    cut_into_tiles(pipe, display);
    /* The glide's copies start now, so the DMA2D works while LVGL draws the rest (begun at the first stripe, they
     * started only after LVGL had drawn a whole tile). */
    if (pipe->glide_due) {
        pipe->in_frame = true;
        begin_frame(pipe, display);
        if (display->inv_p == 0) {
            end_frame(pipe);
        }
    }
}

/* ------------------------------------------------------------------------------------------------ culling */

/* LVGL walks the widget tree once per tile, and visits every child of a widget the tile touches: each visit looks up
 * about five styles (opacity, scale, recolour) before it finds the child outside the tile. With ~38 tiles and ~30 keys
 * a full redraw of the keys spent most of its walk on keys that were nowhere near the tile. For the widgets the UI
 * names (frame_pipe_cull_children), the children a tile cannot touch are hidden, by the flag alone (no invalidation,
 * no event), from the moment LVGL is about to draw the parent until its children are done: LVGL then skips them
 * with one test. The test is LVGL's own (lv_obj_redraw): the child's box grown by its extra draw size against the
 * area the parent's children are drawn in. Children on a layer of their own (transforms, layered opacity) are left
 * to LVGL. Nothing else runs between the two events (the LVGL lock is held), so no one else sees the flags. */
#define CULL_MAX   256
#define CULL_DEPTH 16

static lv_obj_t *s_culled[CULL_MAX];
static int s_culled_n;
static struct {
    lv_obj_t *parent;
    int from;
} s_cull_marks[CULL_DEPTH];
static int s_cull_depth;

static IRAM_ATTR void cull_restore(int from)
{
    while (s_culled_n > from) {
        s_culled[--s_culled_n]->hidden = 0;
    }
}

static void cull_restore_all(void)
{
    cull_restore(0);
    s_cull_depth = 0;
}

static IRAM_ATTR void cull_event(lv_event_t *event)
{
    lv_obj_t *parent = lv_event_get_current_target(event);
    if (lv_event_get_code(event) == LV_EVENT_DRAW_POST_END) {
        if (s_cull_depth > 0 && s_cull_marks[s_cull_depth - 1].parent == parent) {
            --s_cull_depth;
            cull_restore(s_cull_marks[s_cull_depth].from);
        }
        return;
    }
    lv_layer_t *layer = lv_event_get_layer(event);
    /* The cases where LVGL does not walk the children, or walks them more than once (rounded clipping): left alone. */
    if (!layer || layer->opa <= LV_OPA_MIN || s_cull_depth >= CULL_DEPTH ||
        lv_obj_get_style_clip_corner(parent, LV_PART_MAIN)) {
        return;
    }
    lv_area_t box = parent->coords;
    if (lv_obj_is_overflow_visible(parent)) {
        const int32_t ext = lv_obj_get_ext_draw_size(parent);
        lv_area_increase(&box, ext, ext);
    }
    lv_area_t clip;
    if (!lv_area_intersect(&clip, &layer->_clip_area, &box)) {
        return;
    }
    s_cull_marks[s_cull_depth].parent = parent;
    s_cull_marks[s_cull_depth].from = s_culled_n;
    ++s_cull_depth;
    const uint32_t n = lv_obj_get_child_count(parent);
    for (uint32_t i = 0; i < n && s_culled_n < CULL_MAX; ++i) {
        lv_obj_t *child = parent->spec_attr->children[i];
        if (child->hidden || lv_obj_get_layer_type(child) != LV_LAYER_TYPE_NONE) {
            continue;
        }
        lv_area_t area = child->coords, unused;
        const int32_t ext = lv_obj_get_ext_draw_size(child);
        lv_area_increase(&area, ext, ext);
        if (!lv_area_intersect(&unused, &clip, &area)) {
            child->hidden = 1;
            s_culled[s_culled_n++] = child;
            ++s_pipe.stats.culled;
        }
    }
}

void frame_pipe_cull_children(lv_obj_t *parent)
{
    if (parent) {
        lv_obj_add_event_cb(parent, cull_event, LV_EVENT_DRAW_MAIN_BEGIN, NULL);
        lv_obj_add_event_cb(parent, cull_event, LV_EVENT_DRAW_POST_END, NULL);
    }
}

/* ------------------------------------------------------------------------------------------------- LVGL hooks */

static void flush(lv_display_t *display, const lv_area_t *area, uint8_t *pixels)
{
    pipe_t *pipe = &s_pipe;
    bsp_tl_rec("pipe_flush", 1);
    if (pipe->dry_run) {
        lv_display_flush_ready(display);
        bsp_tl_rec("pipe_flush", 0);
        return;
    }
    if (!pipe->in_frame) {
        pipe->in_frame = true;
        begin_frame(pipe, display);
    }

    const int32_t w = lv_area_get_width(area), h = lv_area_get_height(area);
    bsp_tl_val("tile_at", (uint32_t)area->x1 << 16 | (uint32_t)area->y1);
    bsp_tl_val("tile_size", (uint32_t)w << 16 | (uint32_t)h);
    lv_area_t target = *area;
    lv_display_rotate_area(display, &target);
    const bool last = lv_display_flush_is_last(display);
    /* Drawn turned (turned_draw.c): the stripe is already h wide and w tall, a flat 2D copy. Prefer DMA2D (faster than
     * PPA SRM at 250 MHz PSRAM); fall back to PPA when DMA2D is absent or the stripe is not turned. */
    const bool turned = turned_draw_on();
    const uint32_t in_w = (uint32_t)(turned ? h : w), in_h = (uint32_t)(turned ? w : h);
    pipe->stats.flushed_px += (uint64_t)w * (uint64_t)h;
    ++pipe->stats.stripes;
    if (turned && pipe_has_dma2d(pipe)) {
        if (pipe->glide_pending >= DMA2D_BACKLOG - 1) {
            glide_wait(pipe, 1);
        }
        bsp_tl_rec("dma2d_flush", 1);
        esp_err_t err;
        while ((err = dma2d_copy_2d(pipe, pixels, in_w, in_h, 0, 0,
                                    pipe->fb[pipe->back], (uint32_t)pipe->fb_w, (uint32_t)pipe->fb_h,
                                    (uint32_t)target.x1, (uint32_t)target.y1, in_w, in_h,
                                    true, pipe->stripe_done)) == ESP_ERR_INVALID_STATE &&
               pipe->glide_pending > 0) {
            glide_wait(pipe, 1);
        }
        bsp_tl_rec("dma2d_flush", 0);
        if (err == ESP_OK) {
            if (last) {
                if (xSemaphoreTake(pipe->stripe_done, pdMS_TO_TICKS(PPA_TIMEOUT_MS)) != pdTRUE) {
                    ++pipe->stats.ppa_timeouts;
                }
                end_frame(pipe);
                lv_display_flush_ready(display);
            }
            bsp_tl_rec("pipe_flush", 0);
            return;
        }
        ESP_LOGW(TAG, "dma2d stripe %dx%d at %d,%d failed: %s", (int)w, (int)h, (int)area->x1, (int)area->y1,
                 esp_err_to_name(err));
        ++pipe->stats.ppa_errors;
    }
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
    bsp_tl_rec("ppa_srm", 1);
    const esp_err_t err = ppa_do_scale_rotate_mirror(pipe->ppa, &op);
    bsp_tl_rec("ppa_srm", 0);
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
    bsp_tl_rec("pipe_flush", 0);
}

/* LVGL needs a draw buffer back: sleep until the PPA is done with it instead of spinning on core 0. */
static void wait(lv_display_t *display)
{
    (void)display;
    bsp_tl_rec("pipe_wait", 1);
    if (xSemaphoreTake(s_pipe.stripe_done, pdMS_TO_TICKS(PPA_TIMEOUT_MS)) != pdTRUE) {
        ++s_pipe.stats.ppa_timeouts;
    }
    bsp_tl_rec("pipe_wait", 0);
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
    uint32_t scans = pipe->scans;
    const int64_t now = esp_timer_get_time();
    bool new_scan = scans != pipe->paced_scan;
    lv_timer_t *refresh = lv_display_get_refr_timer(pipe->display);
    const bool clean = !refresh || refresh->paused;  /* LVGL pauses it while nothing is invalid */
    if (!new_scan && now - pipe->paced_at_us < PACE_FALLBACK_MS * 1000) {
        if (clean) {
            sync_ahead(pipe);
        }
        return;
    }
    /* A glide frame is only copies into the back buffer, so it cannot start before that buffer leaves the glass. Begun
     * while the last frame still waits for its swap, it would wait for it and end past the next end of scan, and so
     * would every frame after it (each begun as the one before ends). So it waits here for the swap and begins at the
     * start of a scan, with the whole scan ahead of it. Frames LVGL draws may start at once and draw while they wait, but
     * one slow frame then made every one after it late too (a whole scroll, 20 frames and more). So after a frame whose own
     * work fits a scan, the next also waits: one frame is late, not all. */
    if (new_scan && pipe->swap_pending && (pipe->glide_on || pipe->last_work_us < RECOVER_WORK_US)) {
        return;
    }
    /* The UI's own work ran far into this scan: a frame begun now could not be done by its end. The next begins on time and
     * is on the glass as soon. Three times at most, so a UI that is always busy still draws. */
    if (new_scan && pipe->sat_out < 3 && (uint32_t)now - pipe->scan_at_us > SIT_OUT_US && (int32_t)((uint32_t)now - pipe->scan_at_us) > 0) {
        ++pipe->sat_out;
        return;
    }
    pipe->sat_out = 0;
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

    /* The panel may have ended another scan meanwhile (the UI was busy until just before it): the frame drawn now is that
     * scan's, with all of it ahead. */
    int64_t begun = now;
    if (pipe->scans != scans) {
        new_scan = true;
        pipe->paced_scan = scans = pipe->scans;
        begun = pipe->paced_at_us = esp_timer_get_time();
    }

    /* 3. Draw what changed, or else use the idle time to bring the back buffer up to date. */
    if (refresh) {
        if (!refresh->paused) {
            pipe->frame_start_us = (uint32_t)begun;
            pipe->frame_scan = new_scan ? scans : 0;
            pipe->frame_lag_us = new_scan ? (uint32_t)begun - pipe->scan_at_us : 0;
            lv_display_refr_timer(refresh);
            pipe->frame_start_us = 0;  /* nothing was flushed: no frame */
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
    pipe->showing = -1;
    pipe->shown_slot = -1;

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
    lv_display_add_event_cb(display, render_start, LV_EVENT_RENDER_START, NULL);
#if defined(ESP_PLATFORM) && defined(CONFIG_IDF_TARGET_ESP32P4)
    lv_display_add_event_cb(display, render_ready, LV_EVENT_RENDER_READY, NULL);
#endif
    /* Columns as wide as a key until the UI gives its own cuts: LVGL then cuts each into rows that fill a draw buffer. */
    for (int i = 0; i < 8 && i < TILE_CUTS_MAX; ++i) pipe->xcuts[pipe->nx++] = (int16_t)(TILE_DEFAULT_W * (i + 1));
    lv_display_set_rotation(display, rotation);
    lv_display_set_tile_cnt(display, 1);
    turned_draw_start(display);
    pipe->display = display;
    pace_start(pipe, display);
    pipe->stats.stripe_lines = stripe_lines;
    pipe->buffer_px = (uint32_t)(buffer_bytes / sizeof(uint16_t));
    /* The glide and stripe flushes: a background tile in PSRAM and the DMA2D. Without either, LVGL/PPA draw it all. */
    pipe->glide_done = xSemaphoreCreateCounting(64, 0);
#if defined(ESP_PLATFORM) && defined(CONFIG_IDF_TARGET_ESP32P4)
    const dma2d_pool_config_t pool_cfg = {.pool_id = 0};
    if (pipe->glide_done && dma2d_acquire_pool(&pool_cfg, &pipe->dma2d_pool) == ESP_OK) {
        size_t align = 0;
        esp_cache_get_alignment(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA, &align);
        if (align < DMA2D_LL_DESC_ALIGNMENT) {
            align = DMA2D_LL_DESC_ALIGNMENT;
        }
        pipe->desc_sync_size = align > sizeof(dma2d_descriptor_t) ? align : sizeof(dma2d_descriptor_t);
        bool ok = true;
        for (int i = 0; i < DMA2D_SLOTS && ok; ++i) {
            fast_dma2d_slot_t *slot = &pipe->dma2d_slots[i];
            slot->tx_desc = heap_caps_aligned_calloc(align, 1, pipe->desc_sync_size, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
            slot->rx_desc = heap_caps_aligned_calloc(align, 1, pipe->desc_sync_size, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
            slot->placeholder = calloc(1, SIZEOF_DMA2D_TRANS_T);
            slot->cfg = (dma2d_trans_config_t){
                .tx_channel_num = 1,
                .rx_channel_num = 1,
                .channel_flags = DMA2D_CHANNEL_FUNCTION_FLAG_SIBLING,
                .on_job_picked = fast_dma2d_on_picked,
                .user_config = slot,
            };
            atomic_init(&slot->busy, false);
            if (!slot->tx_desc || !slot->rx_desc || !slot->placeholder) {
                ok = false;
            }
        }
        if (ok) {
            pipe->dma2d_check_align = dma2d_get_buffer_alignment_constraint(pipe->fb[0]) > 1 ||
                                      dma2d_get_buffer_alignment_constraint(first) > 1;
            pipe->glide_tile = heap_caps_aligned_calloc(64, (size_t)pipe->fb_w * GLIDE_TILE_ROWS, sizeof(uint16_t),
                                                        MALLOC_CAP_SPIRAM);
        } else {
            dma2d_release_pool(pipe->dma2d_pool);
            pipe->dma2d_pool = NULL;
        }
    }
#else
    const async_memcpy_dma2d_config_t dma2d_config = {.backlog = DMA2D_BACKLOG, .dma_burst_size = GLIDE_DMA2D_BURST};
    if (pipe->glide_done && esp_async_memcpy_install_dma2d(&dma2d_config, &pipe->dma2d) == ESP_OK) {
        pipe->glide_tile = heap_caps_aligned_calloc(64, (size_t)pipe->fb_w * GLIDE_TILE_ROWS, sizeof(uint16_t),
                                                    MALLOC_CAP_SPIRAM);
    }
#endif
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

uint32_t frame_pipe_scan_age_us(void)
{
    return (uint32_t)esp_timer_get_time() - s_pipe.scan_at_us;
}

void frame_pipe_set_rotation(lv_display_rotation_t rotation)
{
    pipe_t *pipe = &s_pipe;
    if (!pipe->display) {
        return;
    }
    frame_pipe_set_glide(NULL);
    lv_display_set_rotation(pipe->display, rotation);
    turned_draw_set_rotation(rotation);
    pipe->changed_n = -1;  /* force a full redraw of both frame buffers in the new orientation */
}

int frame_pipe_trace_take(frame_pipe_trace_t *out, int max)
{
    pipe_t *pipe = &s_pipe;
    trace_note_shown(pipe);
    const uint32_t head = pipe->trace_head;
    uint32_t from = pipe->trace_read;
    if (head - from > TRACE_LEN) {
        from = head - TRACE_LEN;
    }
    if (head - from > (uint32_t)max) {
        from = head - (uint32_t)max;
    }
    int n = 0;
    for (uint32_t i = from; i != head; ++i) {
        out[n++] = s_trace[i % TRACE_LEN];
    }
    pipe->trace_read = head;
    return n;
}

void frame_pipe_set_glide(const frame_pipe_glide_t *glide)
{
    pipe_t *pipe = &s_pipe;
    pipe->glide_on = glide && glide->under && glide->n >= 0 && glide->n <= 2 &&
                     lv_area_get_height(&glide->box) <= pipe->fb_w;
    for (int i = 0; pipe->glide_on && i < glide->n; ++i) {
        pipe->glide_on = glide->pic[i].data && glide->pic[i].h >= lv_area_get_height(&glide->box);
    }
    if (pipe->glide_on) {
        pipe->glide = *glide;
    }
}

void frame_pipe_set_scan_wake(SemaphoreHandle_t wake)
{
    s_pipe.scan_wake = wake;
}

void frame_pipe_set_tile_cuts(const int16_t *xs, int nx, const int16_t *ys, int ny)
{
    pipe_t *pipe = &s_pipe;
    pipe->nx = LV_MIN(nx, TILE_CUTS_MAX);
    pipe->ny = LV_MIN(ny, TILE_CUTS_MAX);
    if (pipe->nx) {
        memcpy(pipe->xcuts, xs, sizeof(int16_t) * (size_t)pipe->nx);
    }
    if (pipe->ny) {
        memcpy(pipe->ycuts, ys, sizeof(int16_t) * (size_t)pipe->ny);
    }
}

/* ------------------------------------------------------------------------------------------- flush bench (FQ_FLUSH) */

/* One full frame of flushes from a draw buffer into the back frame buffer: tiles of `h` landscape lines (turned row
 * length) by `w` columns, `burst` bytes a PPA burst. Microseconds, or -1. The back buffer is garbage afterwards. */
static int64_t flush_frame(pipe_t *pipe, ppa_client_handle_t ppa, int32_t w, int32_t h)
{
    const void *src = pipe->display->buf_1->data;
    const int64_t start = esp_timer_get_time();
    for (int32_t y0 = 0; y0 + h <= pipe->fb_w; y0 += h) {           /* landscape rows = panel x */
        for (int32_t x0 = 0; x0 + w <= pipe->fb_h; x0 += w) {       /* landscape columns = panel rows */
            const ppa_srm_oper_config_t op = {
                .in = {.buffer = src, .pic_w = (uint32_t)h, .pic_h = (uint32_t)w, .block_w = (uint32_t)h,
                       .block_h = (uint32_t)w, .srm_cm = PPA_SRM_COLOR_MODE_RGB565},
                .out = {.buffer = pipe->fb[pipe->back], .buffer_size = (uint32_t)pipe->fb_bytes,
                        .pic_w = (uint32_t)pipe->fb_w, .pic_h = (uint32_t)pipe->fb_h,
                        .block_offset_x = (uint32_t)y0, .block_offset_y = (uint32_t)x0,
                        .srm_cm = PPA_SRM_COLOR_MODE_RGB565},
                .rotation_angle = PPA_SRM_ROTATION_ANGLE_0,
                .scale_x = 1.0f, .scale_y = 1.0f,
                .mode = PPA_TRANS_MODE_BLOCKING,
            };
            if (ppa_do_scale_rotate_mirror(ppa, &op) != ESP_OK) {
                return -1;
            }
        }
    }
    return esp_timer_get_time() - start;
}

/* One PSRAM to PSRAM copy, front frame buffer into the back one: a panel block `w` x `h` at (x, y). Microseconds. */
static int64_t copy_psram(pipe_t *pipe, ppa_client_handle_t ppa, int32_t x, int32_t y, int32_t w, int32_t h)
{
    const ppa_srm_oper_config_t op = {
        .in = {.buffer = pipe->fb[!pipe->back], .pic_w = (uint32_t)pipe->fb_w, .pic_h = (uint32_t)pipe->fb_h,
               .block_w = (uint32_t)w, .block_h = (uint32_t)h, .block_offset_x = (uint32_t)x,
               .block_offset_y = (uint32_t)y, .srm_cm = PPA_SRM_COLOR_MODE_RGB565},
        .out = {.buffer = pipe->fb[pipe->back], .buffer_size = (uint32_t)pipe->fb_bytes,
                .pic_w = (uint32_t)pipe->fb_w, .pic_h = (uint32_t)pipe->fb_h,
                .block_offset_x = (uint32_t)x, .block_offset_y = (uint32_t)y, .srm_cm = PPA_SRM_COLOR_MODE_RGB565},
        .rotation_angle = PPA_SRM_ROTATION_ANGLE_0,
        .scale_x = 1.0f, .scale_y = 1.0f,
        .mode = PPA_TRANS_MODE_BLOCKING,
    };
    const int64_t start = esp_timer_get_time();
    if (ppa_do_scale_rotate_mirror(ppa, &op) != ESP_OK) {
        return -1;
    }
    return esp_timer_get_time() - start;
}

/* One full frame of flushes via DMA2D from internal draw buffer into PSRAM back buffer. */
static int64_t flush_frame_dma2d(pipe_t *pipe, int32_t w, int32_t h)
{
    if (!pipe_has_dma2d(pipe)) {
        return -1;
    }
    const void *src = pipe->display->buf_1->data;
    const int64_t start = esp_timer_get_time();
    for (int32_t y0 = 0; y0 + h <= pipe->fb_w; y0 += h) {
        for (int32_t x0 = 0; x0 + w <= pipe->fb_h; x0 += w) {
            if (dma2d_copy_2d(pipe, src, (uint32_t)h, (uint32_t)w, 0, 0,
                              pipe->fb[pipe->back], (uint32_t)pipe->fb_w, (uint32_t)pipe->fb_h,
                              (uint32_t)y0, (uint32_t)x0, (uint32_t)h, (uint32_t)w,
                              true, pipe->stripe_done) != ESP_OK ||
                xSemaphoreTake(pipe->stripe_done, pdMS_TO_TICKS(PPA_TIMEOUT_MS)) != pdTRUE) {
                return -1;
            }
        }
    }
    return esp_timer_get_time() - start;
}

int frame_pipe_bench_flush(char *json, size_t size)
{
    pipe_t *pipe = &s_pipe;
    if (!pipe->display) {
        return snprintf(json, size, "{}");
    }
    static const struct { int32_t w, h; } shapes[] = {
        {1280, 32}, {640, 64}, {160, 256}, {157, 177}, {128, 320}, {80, 512}, {51, 800},
    };
    int used = snprintf(json, size, "{");
    for (size_t i = 0; i < sizeof(shapes) / sizeof(shapes[0]); ++i) {
        if ((uint32_t)(shapes[i].w * shapes[i].h) > pipe->buffer_px) {
            continue;
        }
        int64_t best = INT64_MAX;
        for (int run = 0; run < 3; ++run) {
            const int64_t us = flush_frame_dma2d(pipe, shapes[i].w, shapes[i].h);
            best = us >= 0 && us < best ? us : best;
        }
        const int32_t full = (pipe->fb_w / shapes[i].h) * shapes[i].h * (pipe->fb_h / shapes[i].w) * shapes[i].w;
        used += snprintf(json + used, size - (size_t)used, "%s\"d2d_%dx%d\":%.2f", used > 1 ? "," : "",
                         (int)shapes[i].w, (int)shapes[i].h,
                         best == INT64_MAX ? -1.0 : best / 1000.0 * (pipe->fb_w * pipe->fb_h) / (double)full);
    }
    for (int b = 0; b < 2; ++b) {
        const ppa_client_config_t config = {
            .oper_type = PPA_OPERATION_SRM,
            .max_pending_trans_num = 1,
            .data_burst_length = b ? PPA_DATA_BURST_LENGTH_128 : PPA_DATA_BURST_LENGTH_64,
        };
        ppa_client_handle_t ppa = NULL;
        if (ppa_register_client(&config, &ppa) != ESP_OK) {
            continue;
        }
        for (size_t i = 0; i < sizeof(shapes) / sizeof(shapes[0]); ++i) {
            if ((uint32_t)(shapes[i].w * shapes[i].h) > pipe->buffer_px) {
                continue;
            }
            int64_t best = INT64_MAX;
            for (int run = 0; run < 3; ++run) {
                const int64_t us = flush_frame(pipe, ppa, shapes[i].w, shapes[i].h);
                best = us >= 0 && us < best ? us : best;
            }
            const int32_t full = (pipe->fb_w / shapes[i].h) * shapes[i].h * (pipe->fb_h / shapes[i].w) * shapes[i].w;
            used += snprintf(json + used, size - (size_t)used, "%s\"b%d_%dx%d\":%.2f", used > 1 ? "," : "",
                             b ? 128 : 64, (int)shapes[i].w, (int)shapes[i].h,
                             best == INT64_MAX ? -1.0 : best / 1000.0 * (pipe->fb_w * pipe->fb_h) / (double)full);
        }
        /* PSRAM to PSRAM: the keys area of a swipe (706 x 1120 panel pixels), the whole screen, a 64-row step. */
        static const struct { int32_t x, y, w, h; const char *name; } blocks[] = {
            {18, 132, 706, 1120, "keys"}, {0, 0, 800, 1280, "full"}, {0, 0, 800, 64, "rows64"},
        };
        for (size_t i = 0; i < sizeof(blocks) / sizeof(blocks[0]); ++i) {
            int64_t best = INT64_MAX;
            for (int run = 0; run < 3; ++run) {
                const int64_t us = copy_psram(pipe, ppa, blocks[i].x, blocks[i].y, blocks[i].w, blocks[i].h);
                best = us >= 0 && us < best ? us : best;
            }
            used += snprintf(json + used, size - (size_t)used, ",\"b%d_psram_%s\":%.2f", b ? 128 : 64, blocks[i].name,
                             best == INT64_MAX ? -1.0 : best / 1000.0);
        }
        ppa_unregister_client(ppa);
    }
    used += snprintf(json + used, size - (size_t)used, "}");
    return used;
}
