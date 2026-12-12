/*
 * Board-only speed tests for the frame pipeline (FQ_BENCH, docs/PROTOCOL.md). They answer the questions that decide
 * how Tessera reaches 60 fps on this panel (.local research notes, "60 fps"):
 *   - how fast the PPA turns a whole frame, with its source in internal RAM or PSRAM, and writing to PSRAM or to
 *     internal RAM (is the PSRAM write side the limit, or the PPA itself?);
 *   - how fast plain DMA and the CPU move a frame's worth of pixels into PSRAM (the cost of drawing a frame in
 *     internal RAM tiles already in the panel's orientation and copying them out, with no turn at all);
 *   - the copy that design needs: LVGL cuts the landscape screen into 1280 x 32 stripes, which drawn in the panel's
 *     orientation are 32 x 1280 bands, so each lands in the frame buffer as 1280 rows of only 64 bytes. The same with
 *     64-line stripes (the pipeline's first choice): 64 x 1280 bands, rows of 128 bytes, one PSRAM cache line.
 * Every test moves one full panel frame (800 x 1280 RGB565, 2 MB) in 32-line stripes, as the pipeline does, runs three
 * times and reports the best run. The frame buffers on the glass are not touched; the panel keeps scanning, so the
 * numbers include its constant PSRAM reads, as real frames do.
 */
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include "bsp/esp-bsp.h"
#include "driver/ppa.h"
#include "esp_async_memcpy.h"
#include "esp_cache.h"
#include "esp_chip_info.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "sdkconfig.h"

#define PANEL_W  800
#define PANEL_H  1280
#define STRIPE   32                 /* lines of the landscape screen in one stripe, as main.cpp sets the pipeline */
#define STRIPES  (PANEL_W / STRIPE)  /* the landscape screen is 800 lines tall */
#define TILE_PX  (PANEL_H * STRIPE)  /* a landscape stripe: 1280 x 32 */
#define TILE_BYTES (TILE_PX * 2)
#define FRAME_BYTES (PANEL_W * PANEL_H * 2)
#define RUNS 3

typedef struct {
    ppa_client_handle_t ppa;
    async_memcpy_handle_t dma;
    SemaphoreHandle_t dma_done;
    uint16_t *tile_int, *tile_int_out, *tile_psram, *frame_psram, *frame_psram_src;
    uint16_t *band_wide;  /* a 64 x 1280 band in internal RAM, for the 64-line cases (allocated last) */
} bench_t;

/* -------------------------------------------------------------------------------------------------------- PPA */

typedef enum { TO_PANEL_TURNED, TO_LANDSCAPE_FLAT, TO_INTERNAL_TURNED, BAND_TO_PANEL, WIDE_BAND_TO_PANEL } ppa_target_t;

/* One frame through the PPA: every stripe from `src`, written as `target` says. Returns microseconds, or -1. */
static int64_t ppa_frame(bench_t *b, const uint16_t *src, ppa_target_t target)
{
    const int64_t start = esp_timer_get_time();
    for (int i = 0; i < STRIPES; ++i) {
        ppa_srm_oper_config_t op = {
            .in = {
                .buffer = src,
                .pic_w = PANEL_H,
                .pic_h = STRIPE,
                .block_w = PANEL_H,
                .block_h = STRIPE,
                .srm_cm = PPA_SRM_COLOR_MODE_RGB565,
            },
            .out = {.srm_cm = PPA_SRM_COLOR_MODE_RGB565},
            .rotation_angle = PPA_SRM_ROTATION_ANGLE_90,
            .scale_x = 1.0f,
            .scale_y = 1.0f,
            .mode = PPA_TRANS_MODE_BLOCKING,
        };
        switch (target) {
        case TO_PANEL_TURNED:  /* the pipeline's own job: a turned stripe becomes a 32-pixel column band of the panel */
            op.out.buffer = b->frame_psram;
            op.out.buffer_size = FRAME_BYTES;
            op.out.pic_w = PANEL_W;
            op.out.pic_h = PANEL_H;
            op.out.block_offset_x = (uint32_t)(i * STRIPE);
            break;
        case TO_LANDSCAPE_FLAT:  /* no turn: does turning cost anything over a plain PPA copy? */
            op.rotation_angle = PPA_SRM_ROTATION_ANGLE_0;
            op.out.buffer = b->frame_psram;
            op.out.buffer_size = FRAME_BYTES;
            op.out.pic_w = PANEL_H;
            op.out.pic_h = PANEL_W;
            op.out.block_offset_y = (uint32_t)(i * STRIPE);
            break;
        case BAND_TO_PANEL:  /* a 32 x 1280 band already in the panel's orientation, copied flat into its column */
        case WIDE_BAND_TO_PANEL:  /* the same with 64 x 1280 bands, half as many */
            if (target == WIDE_BAND_TO_PANEL && i >= STRIPES / 2) {
                return esp_timer_get_time() - start;
            }
            op.in.buffer = target == WIDE_BAND_TO_PANEL ? b->band_wide : src;
            op.in.pic_w = op.in.block_w = target == WIDE_BAND_TO_PANEL ? 2 * STRIPE : STRIPE;
            op.in.pic_h = op.in.block_h = PANEL_H;
            op.rotation_angle = PPA_SRM_ROTATION_ANGLE_0;
            op.out.buffer = b->frame_psram;
            op.out.buffer_size = FRAME_BYTES;
            op.out.pic_w = PANEL_W;
            op.out.pic_h = PANEL_H;
            op.out.block_offset_x = (uint32_t)(i * (int)op.in.block_w);
            break;
        case TO_INTERNAL_TURNED:  /* turned into internal RAM: is writing PSRAM what makes the PPA slow? */
            op.out.buffer = b->tile_int_out;
            op.out.buffer_size = TILE_BYTES;
            op.out.pic_w = STRIPE;
            op.out.pic_h = PANEL_H;
            break;
        }
        if (ppa_do_scale_rotate_mirror(b->ppa, &op) != ESP_OK) {
            return -1;
        }
    }
    return esp_timer_get_time() - start;
}

/* ----------------------------------------------------------------------------------------------- DMA and CPU */

static bool dma_isr(async_memcpy_handle_t handle, async_memcpy_event_t *event, void *arg)
{
    (void)handle;
    (void)event;
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR((SemaphoreHandle_t)arg, &woken);
    return woken == pdTRUE;
}

/* A frame copied stripe by stripe from internal RAM into PSRAM by the AXI GDMA: what drawing in the panel's own
 * orientation would cost on top of the drawing. */
static int64_t dma_frame(bench_t *b)
{
    const int64_t start = esp_timer_get_time();
    for (int i = 0; i < STRIPES; ++i) {
        uint8_t *dst = (uint8_t *)b->frame_psram + (size_t)i * TILE_BYTES;
        if (esp_async_memcpy(b->dma, dst, b->tile_int, TILE_BYTES, dma_isr, b->dma_done) != ESP_OK ||
            xSemaphoreTake(b->dma_done, pdMS_TO_TICKS(200)) != pdTRUE) {
            return -1;
        }
    }
    return esp_timer_get_time() - start;
}

/* The CPU copying a frame into PSRAM, cache write-back included (the panel's DMA reads PSRAM, not the cache). */
static int64_t cpu_frame(const uint16_t *src, size_t src_step, uint16_t *dst)
{
    const int64_t start = esp_timer_get_time();
    for (int i = 0; i < STRIPES; ++i) {
        memcpy((uint8_t *)dst + (size_t)i * TILE_BYTES, (const uint8_t *)src + (size_t)i * src_step, TILE_BYTES);
    }
    esp_cache_msync(dst, FRAME_BYTES, ESP_CACHE_MSYNC_FLAG_DIR_C2M);
    return esp_timer_get_time() - start;
}

/* The CPU copying `width` x 1280 bands into their columns of the frame buffer: 1280 rows of width x 2 bytes each. */
static int64_t cpu_bands(const uint16_t *band, uint16_t *frame, int width)
{
    const int64_t start = esp_timer_get_time();
    for (int i = 0; i < PANEL_W / width; ++i) {
        for (int row = 0; row < PANEL_H; ++row) {
            memcpy(frame + (size_t)row * PANEL_W + (size_t)i * width, band + (size_t)row * width, (size_t)width * 2);
        }
    }
    esp_cache_msync(frame, FRAME_BYTES, ESP_CACHE_MSYNC_FLAG_DIR_C2M);
    return esp_timer_get_time() - start;
}

/* ------------------------------------------------------------------------------------------------------ report */

static int64_t best_of(int64_t (*run)(bench_t *, int), bench_t *b, int which)
{
    int64_t best = -1;
    for (int r = 0; r < RUNS; ++r) {
        const int64_t us = run(b, which);
        if (us < 0) {
            return -1;
        }
        if (best < 0 || us < best) {
            best = us;
        }
    }
    return best;
}

enum { PPA_SRAM, PPA_PSRAM, PPA_FLAT, PPA_SRAM_TO_SRAM, DMA_SRAM_TO_PSRAM, CPU_SRAM_TO_PSRAM, CPU_PSRAM_TO_PSRAM,
       PPA_BANDS, CPU_BANDS, PPA_WIDE_BANDS, CPU_WIDE_BANDS };

static int64_t run_one(bench_t *b, int which)
{
    switch (which) {
    case PPA_SRAM: return b->tile_int ? ppa_frame(b, b->tile_int, TO_PANEL_TURNED) : -1;
    case PPA_PSRAM: return ppa_frame(b, b->tile_psram, TO_PANEL_TURNED);
    case PPA_FLAT: return b->tile_int ? ppa_frame(b, b->tile_int, TO_LANDSCAPE_FLAT) : -1;
    case PPA_SRAM_TO_SRAM: return b->tile_int && b->tile_int_out ? ppa_frame(b, b->tile_int, TO_INTERNAL_TURNED) : -1;
    case DMA_SRAM_TO_PSRAM: return b->tile_int && b->dma ? dma_frame(b) : -1;
    case CPU_SRAM_TO_PSRAM: return b->tile_int ? cpu_frame(b->tile_int, 0, b->frame_psram) : -1;
    case CPU_PSRAM_TO_PSRAM: return cpu_frame(b->frame_psram_src, TILE_BYTES, b->frame_psram);
    case PPA_BANDS: return b->tile_int ? ppa_frame(b, b->tile_int, BAND_TO_PANEL) : -1;
    case CPU_BANDS: return b->tile_int ? cpu_bands(b->tile_int, b->frame_psram, STRIPE) : -1;
    case PPA_WIDE_BANDS: return b->band_wide ? ppa_frame(b, b->band_wide, WIDE_BAND_TO_PANEL) : -1;
    case CPU_WIDE_BANDS: return b->band_wide ? cpu_bands(b->band_wide, b->frame_psram, 2 * STRIPE) : -1;
    default: return -1;
    }
}

static int add(char *json, size_t size, int used, const char *name, int64_t us)
{
    if (used < 0 || (size_t)used >= size) {
        return used;
    }
    /* Microseconds for a whole frame, and the frames a second that alone would allow (-1: not run). */
    const double fps = us > 0 ? 1e6 / (double)us : -1.0;
    return used + snprintf(json + used, size - (size_t)used, ",\"%s\":{\"us\":%" PRId64 ",\"fps\":%.1f}", name, us, fps);
}

esp_err_t bsp_display_bench_memory(char *json, size_t size)
{
    bench_t b = {0};
    esp_err_t err = ESP_OK;
    b.tile_int = heap_caps_aligned_calloc(128, 1, TILE_BYTES, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
    b.tile_int_out = heap_caps_aligned_calloc(128, 1, TILE_BYTES, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
    b.tile_psram = heap_caps_aligned_calloc(128, 1, TILE_BYTES, MALLOC_CAP_SPIRAM);
    b.frame_psram = heap_caps_aligned_calloc(128, 1, FRAME_BYTES, MALLOC_CAP_SPIRAM);
    b.frame_psram_src = heap_caps_aligned_calloc(128, 1, FRAME_BYTES, MALLOC_CAP_SPIRAM);
    b.dma_done = xSemaphoreCreateBinary();
    if (!b.tile_psram || !b.frame_psram || !b.frame_psram_src || !b.dma_done) {
        err = ESP_ERR_NO_MEM;
        goto done;
    }
    /* Not blank: a pattern, so no part of the memory system can shortcut zeros. */
    for (int i = 0; i < TILE_PX; ++i) {
        const uint16_t v = (uint16_t)(i * 2654435761u >> 16);
        b.tile_psram[i] = v;
        if (b.tile_int) {
            b.tile_int[i] = v;
        }
    }
    memset(b.frame_psram_src, 0x5A, FRAME_BYTES);
    esp_cache_msync(b.tile_psram, TILE_BYTES, ESP_CACHE_MSYNC_FLAG_DIR_C2M);
    esp_cache_msync(b.frame_psram_src, FRAME_BYTES, ESP_CACHE_MSYNC_FLAG_DIR_C2M);

    const ppa_client_config_t ppa_config = {
        .oper_type = PPA_OPERATION_SRM,
        .max_pending_trans_num = 1,
        .data_burst_length = PPA_DATA_BURST_LENGTH_64,  /* as the pipeline uses it */
    };
    err = ppa_register_client(&ppa_config, &b.ppa);
    if (err != ESP_OK) {
        goto done;
    }
    async_memcpy_config_t dma_config = ASYNC_MEMCPY_DEFAULT_CONFIG();
    dma_config.backlog = 2;
    dma_config.dma_burst_size = 64;
    if (esp_async_memcpy_install_gdma_axi(&dma_config, &b.dma) != ESP_OK) {
        b.dma = NULL;  /* reported as not run */
    }

    esp_chip_info_t chip;
    esp_chip_info(&chip);
    int used = snprintf(json, size,
                        "{\"chipRev\":%u,\"cpuMhz\":%d,\"psramMhz\":%d,\"stripeLines\":%" PRIu32 ",\"drawInternal\":%s,"
                        "\"internalFree\":%u,\"internalLargest\":%u,\"benchInternal\":%s",
                        (unsigned)chip.revision, CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ, CONFIG_SPIRAM_SPEED,
                        bsp_display_stripe_lines(), bsp_display_draws_in_internal_ram() ? "true" : "false",
                        (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                        (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
                        b.tile_int && b.tile_int_out ? "true" : "false");
    static const char *const names[] = {"ppaTurnFromInternal", "ppaTurnFromPsram", "ppaCopyNoTurn",
                                        "ppaTurnInternalToInternal", "dmaInternalToPsram", "cpuInternalToPsram",
                                        "cpuPsramToPsram", "ppaBandsFromInternal", "cpuBandsFromInternal",
                                        "ppaWideBandsFromInternal", "cpuWideBandsFromInternal"};
    for (int which = PPA_SRAM; which <= CPU_BANDS; ++which) {
        used = add(json, size, used, names[which], best_of(run_one, &b, which));
    }
    /* The 64-line cases need a 160 KB band in internal RAM: made from the room the 32-line tiles leave. */
    heap_caps_free(b.tile_int_out);
    heap_caps_free(b.tile_int);
    b.tile_int_out = b.tile_int = NULL;
    b.band_wide = heap_caps_aligned_calloc(128, 1, (size_t)TILE_BYTES * 2, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
    if (b.band_wide) {
        for (int i = 0; i < 2 * TILE_PX; ++i) {
            b.band_wide[i] = (uint16_t)(i * 2654435761u >> 16);
        }
    }
    for (int which = PPA_WIDE_BANDS; which <= CPU_WIDE_BANDS; ++which) {
        used = add(json, size, used, names[which], best_of(run_one, &b, which));
    }
    if (used >= 0 && (size_t)used < size) {
        snprintf(json + used, size - (size_t)used, "}");
    }

done:
    if (b.dma) {
        esp_async_memcpy_uninstall(b.dma);
    }
    if (b.ppa) {
        ppa_unregister_client(b.ppa);
    }
    if (b.dma_done) {
        vSemaphoreDelete(b.dma_done);
    }
    heap_caps_free(b.tile_int);
    heap_caps_free(b.tile_int_out);
    heap_caps_free(b.tile_psram);
    heap_caps_free(b.frame_psram);
    heap_caps_free(b.frame_psram_src);
    heap_caps_free(b.band_wide);
    if (err != ESP_OK) {
        snprintf(json, size, "{\"error\":\"%s\"}", esp_err_to_name(err));
    }
    return err;
}

/* --------------------------------------------------------------------------------------- PSRAM to PSRAM copies */

#include "esp_private/async_memcpy_dma2d.h"

#define BENCH_MIN(a, b) ((a) < (b) ? (a) : (b))

static bool dma2d_isr(async_memcpy_dma2d_handle_t handle, async_memcpy_dma2d_event_data_t *event, void *arg)
{
    (void)handle;
    (void)event;
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR((SemaphoreHandle_t)arg, &woken);
    return woken == pdTRUE;
}

/* What moving pictures around in PSRAM costs, by each engine that can: a whole frame (2 MB, contiguous) by the AXI
 * GDMA, and a whole frame and a keys-area window (706 x 1120 panel pixels, what a swipe moves) by the DMA2D. (The GDMA
 * cannot copy the window row by row: its PSRAM rows must start and end on cache lines.) */
int bsp_display_bench_copy(char *json, size_t size)
{
    uint16_t *src = heap_caps_aligned_calloc(128, 1, FRAME_BYTES, MALLOC_CAP_SPIRAM);
    uint16_t *dst = heap_caps_aligned_calloc(128, 1, FRAME_BYTES, MALLOC_CAP_SPIRAM);
    SemaphoreHandle_t done = xSemaphoreCreateBinary();
    int used = snprintf(json, size, "{");
    if (!src || !dst || !done) {
        used += snprintf(json + used, size - (size_t)used, "\"error\":\"no memory\"");
        goto out;
    }
    for (int i = 0; i < PANEL_W * PANEL_H; ++i) {
        src[i] = (uint16_t)(i * 2654435761u >> 16);
    }
    esp_cache_msync(src, FRAME_BYTES, ESP_CACHE_MSYNC_FLAG_DIR_C2M);
    for (int burst = 32; burst <= 128; burst *= 2) {
        async_memcpy_config_t config = ASYNC_MEMCPY_DEFAULT_CONFIG();
        config.backlog = 32;
        config.dma_burst_size = (size_t)burst;
        async_memcpy_handle_t dma = NULL;
        if (esp_async_memcpy_install_gdma_axi(&config, &dma) != ESP_OK) {
            continue;
        }
        int64_t best_full = INT64_MAX;
        for (int run = 0; run < RUNS; ++run) {
            int64_t start = esp_timer_get_time();
            bool ok = true;
            for (int part = 0; part < 4 && ok; ++part) {  /* 512 KB a request */
                ok = esp_async_memcpy(dma, (uint8_t *)dst + part * (FRAME_BYTES / 4), (uint8_t *)src + part * (FRAME_BYTES / 4),
                                      FRAME_BYTES / 4, dma_isr, done) == ESP_OK &&
                     xSemaphoreTake(done, pdMS_TO_TICKS(500)) == pdTRUE;
            }
            if (ok) {
                best_full = BENCH_MIN(best_full, esp_timer_get_time() - start);
            }
        }
        esp_async_memcpy_uninstall(dma);
        used += snprintf(json + used, size - (size_t)used, "%s\"gdma%d_full\":%.2f", used > 1 ? "," : "", burst,
                         best_full == INT64_MAX ? -1.0 : best_full / 1000.0);
    }
    for (int burst = 64; burst <= 128; burst *= 2) {
        const async_memcpy_dma2d_config_t config = {.backlog = 4, .dma_burst_size = (size_t)burst};
        async_memcpy_dma2d_handle_t dma2d = NULL;
        esp_err_t err = esp_async_memcpy_install_dma2d(&config, &dma2d);
        if (err != ESP_OK) {
            used += snprintf(json + used, size - (size_t)used, ",\"dma2d%d\":\"%s\"", burst, esp_err_to_name(err));
            continue;
        }
        int64_t best = INT64_MAX, best_full = INT64_MAX;
        for (int run = 0; run < RUNS; ++run) {
            const async_memcpy_dma2d_trans_desc_t window = {
                .src_buffer = src, .src_stride = 706, .src_height = 1120,
                .dst_buffer = dst, .dst_stride = PANEL_W, .dst_height = PANEL_H, .dst_x = 76, .dst_y = 132,
                .copy_width = 706, .copy_height = 1120, .pixel_format = ESP_COLOR_FOURCC_RGB16,
            };
            int64_t start = esp_timer_get_time();
            err = esp_async_memcpy_dma2d(dma2d, &window, dma2d_isr, done);
            if (err == ESP_OK && xSemaphoreTake(done, pdMS_TO_TICKS(500)) == pdTRUE) {
                best = BENCH_MIN(best, esp_timer_get_time() - start);
            }
            const async_memcpy_dma2d_trans_desc_t full = {
                .src_buffer = src, .src_stride = PANEL_W, .src_height = PANEL_H,
                .dst_buffer = dst, .dst_stride = PANEL_W, .dst_height = PANEL_H,
                .copy_width = PANEL_W, .copy_height = PANEL_H, .pixel_format = ESP_COLOR_FOURCC_RGB16,
            };
            start = esp_timer_get_time();
            err = esp_async_memcpy_dma2d(dma2d, &full, dma2d_isr, done);
            if (err == ESP_OK && xSemaphoreTake(done, pdMS_TO_TICKS(500)) == pdTRUE) {
                best_full = BENCH_MIN(best_full, esp_timer_get_time() - start);
            }
        }
        esp_async_memcpy_uninstall_dma2d(dma2d);
        used += snprintf(json + used, size - (size_t)used, ",\"dma2d%d_keys\":%.2f,\"dma2d%d_full\":%.2f", burst,
                         best == INT64_MAX ? -1.0 : best / 1000.0, burst, best_full == INT64_MAX ? -1.0 : best_full / 1000.0);
    }
    /* Two DMA2D handles at once, each half of the keys window: do two channels share PSRAM better than one? */
    {
        const async_memcpy_dma2d_config_t config = {.backlog = 4, .dma_burst_size = 128};
        async_memcpy_dma2d_handle_t two[2] = {NULL, NULL};
        SemaphoreHandle_t both = xSemaphoreCreateCounting(4, 0);
        if (both && esp_async_memcpy_install_dma2d(&config, &two[0]) == ESP_OK &&
            esp_async_memcpy_install_dma2d(&config, &two[1]) == ESP_OK) {
            int64_t best = INT64_MAX;
            for (int run = 0; run < RUNS; ++run) {
                const int64_t start = esp_timer_get_time();
                bool ok = true;
                for (int half = 0; half < 2; ++half) {
                    const async_memcpy_dma2d_trans_desc_t window = {
                        .src_buffer = src, .src_stride = 706, .src_height = 1120, .src_y = (uint32_t)half * 560,
                        .dst_buffer = dst, .dst_stride = PANEL_W, .dst_height = PANEL_H, .dst_x = 76,
                        .dst_y = 132 + (uint32_t)half * 560,
                        .copy_width = 706, .copy_height = 560, .pixel_format = ESP_COLOR_FOURCC_RGB16,
                    };
                    ok = ok && esp_async_memcpy_dma2d(two[half], &window, dma2d_isr, both) == ESP_OK;
                }
                ok = ok && xSemaphoreTake(both, pdMS_TO_TICKS(500)) == pdTRUE && xSemaphoreTake(both, pdMS_TO_TICKS(500)) == pdTRUE;
                if (ok) {
                    best = BENCH_MIN(best, esp_timer_get_time() - start);
                }
            }
            used += snprintf(json + used, size - (size_t)used, ",\"dma2d128x2_keys\":%.2f", best == INT64_MAX ? -1.0 : best / 1000.0);
        } else {
            used += snprintf(json + used, size - (size_t)used, ",\"dma2d128x2_keys\":\"no second channel\"");
        }
        for (int i = 0; i < 2; ++i) {
            if (two[i]) {
                esp_async_memcpy_uninstall_dma2d(two[i]);
            }
        }
        if (both) {
            vSemaphoreDelete(both);
        }
    }
    /* Correct? The last copy's first row, checked by the CPU. */
    esp_cache_msync(dst, FRAME_BYTES, ESP_CACHE_MSYNC_FLAG_DIR_M2C);
    used += snprintf(json + used, size - (size_t)used, ",\"same\":%s", memcmp(dst, src, PANEL_W * 2) ? "false" : "true");
out:
    used += snprintf(json + used, size - (size_t)used, "}");
    if (done) {
        vSemaphoreDelete(done);
    }
    heap_caps_free(src);
    heap_caps_free(dst);
    return used;
}
