/*
 * Drawing straight into the panel's own orientation (docs/WS10.md, "Frame pipeline").
 *
 * The panel scans 800 x 1280 portrait and the UI is 1280 x 800 landscape. Turning finished stripes costs a full extra
 * pass over every pixel (the PPA needs over 20 ms for a whole screen, more than a 60 Hz frame). So the display's draw
 * buffers hold their stripe already turned, and the flush is a flat copy.
 *
 * LVGL itself keeps working in landscape: layout, invalidation, touch and every draw task are unchanged. All of its
 * software drawing ends in lv_draw_sw_blend(), and LVGL lets a blend handler take that over per colour format.
 * For the display's own buffers this handler:
 *   - fills solid, opaque rectangles straight into the turned stripe (most of a screen's pixels), and
 *   - for anything else (text, rounded corners, images, transparency) copies the few pixels it covers out of the
 *     turned stripe into a small upright tile in internal RAM, lets LVGL's own blend code do the work there, and puts
 *     the tile back. LVGL's blend code runs unchanged, so every source format and blend mode stays exact.
 * Every other RGB565 layer (key snapshots, layers with opacity) is blended exactly as LVGL would do it.
 *
 * Index of a landscape pixel (lx, ly) of a w x h stripe in the turned buffer (h pixels a row, w rows), from
 * lv_display_rotate_area():  rotation 90: (w-1-lx) * h + ly     rotation 270: lx * h + (h-1-ly)
 */
#include "turned_draw.h"
#include "bsp/label_run.h"

#include <stdatomic.h>
#include <string.h>
#include "sdkconfig.h"
#if __has_include("esp_attr.h")
#include "esp_attr.h"
#endif
#ifndef IRAM_ATTR
#define IRAM_ATTR
#endif
#ifndef EXT_RAM_BSS_ATTR
#define EXT_RAM_BSS_ATTR
#endif
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "lvgl_private.h"
#include "src/draw/lv_draw_private.h"
#include "src/draw/sw/lv_draw_sw_mask_private.h"
#include "src/draw/sw/blend/lv_draw_sw_blend_private.h"
#include "src/draw/sw/blend/lv_draw_sw_blend_to_rgb565.h"

static const char *TAG = "turned";

/* Upright fallback tile per drawing thread: 2048 pixels (4 KB each, 28 rows of a 72 px icon). Almost all drawing
 * (solid fills, rounded rects, text, icons, translucent fills, RGB565 images) runs directly in the turned stripe
 * without touching this tile, freeing 24 KB of internal RAM over the old 8192-pixel tiles. */
#define TILE_PX     2048
#define TILE_SLOTS  4

typedef struct {
    lv_display_t *display;
    const void *buf[2];         /* the display's draw buffers */
    bool flip_x;                /* rotation 90: landscape column lx is turned row w-1-lx (else lx) */
    bool flip_y;                /* rotation 270: landscape row ly is turned column h-1-ly (else ly) */
    bool can_turn;              /* the display has a quarter turn */
    volatile bool on;
    atomic_int tiles_taken;
    uint16_t *tile[TILE_SLOTS];
} turned_t;

static turned_t s_turned;

/* ------------------------------------------------------------------------------------------------ LVGL's blend */

/* What lv_draw_sw_blend() does after clipping, for an RGB565 destination at `dest` (the pixel at area->x1, y1). */
static void blend_rgb565(const lv_draw_sw_blend_dsc_t *dsc, const lv_area_t *area, void *dest, int32_t dest_stride,
                         const lv_area_t *relative)
{
    const lv_opa_t *mask = (dsc->mask_buf && dsc->mask_res != LV_DRAW_SW_MASK_RES_FULL_COVER) ? dsc->mask_buf : NULL;
    int32_t mask_stride = 0;
    if (mask) {
        mask_stride = dsc->mask_stride ? dsc->mask_stride : lv_area_get_width(dsc->mask_area);
        mask += mask_stride * (area->y1 - dsc->mask_area->y1) + (area->x1 - dsc->mask_area->x1);
    }

    if (dsc->src_buf == NULL) {
        lv_draw_sw_blend_fill_dsc_t fill = {
            .dest_buf = dest,
            .dest_w = lv_area_get_width(area),
            .dest_h = lv_area_get_height(area),
            .dest_stride = dest_stride,
            .mask_buf = mask,
            .mask_stride = mask_stride,
            .color = dsc->color,
            .opa = dsc->opa,
            .relative_area = *relative,
        };
        lv_draw_sw_blend_color_to_rgb565(&fill);
        return;
    }

    const uint8_t *src = dsc->src_buf;
    src += dsc->src_stride * (uint32_t)(area->y1 - dsc->src_area->y1);
    src += ((uint32_t)(area->x1 - dsc->src_area->x1) * lv_color_format_get_bpp(dsc->src_color_format)) >> 3;
    lv_draw_sw_blend_image_dsc_t image = {
        .dest_buf = dest,
        .dest_w = lv_area_get_width(area),
        .dest_h = lv_area_get_height(area),
        .dest_stride = dest_stride,
        .mask_buf = mask,
        .mask_stride = mask_stride,
        .src_buf = src,
        .src_stride = (int32_t)dsc->src_stride,
        .src_color_format = dsc->src_color_format,
        .opa = dsc->opa,
        .blend_mode = dsc->blend_mode,
        .relative_area = *relative,
        .src_area = *dsc->src_area,
    };
    lv_area_move(&image.src_area, relative->x1 - area->x1, relative->y1 - area->y1);
    lv_draw_sw_blend_image_to_rgb565(&image);
}

/* ------------------------------------------------------------------------------------------------- turned stripe */

typedef struct {
    uint16_t *base;
    int32_t x0, y0;     /* the stripe's top-left corner in screen coordinates */
    int32_t w, h;       /* landscape size: the turned stripe has w rows of h pixels */
} stripe_t;

/* The turned row that holds screen column x, and where screen row y sits in it. */
static inline uint16_t *row_of(const stripe_t *s, int32_t x)
{
    const int32_t lx = x - s->x0;
    return s->base + (size_t)(s_turned.flip_x ? s->w - 1 - lx : lx) * (size_t)s->h;
}

/* From one screen column's turned row to the next one's (x + 1). */
static inline int32_t next_row(const stripe_t *s)
{
    return s_turned.flip_x ? -s->h : s->h;
}

static inline int32_t col_of(const stripe_t *s, int32_t y)
{
    const int32_t ly = y - s->y0;
    return s_turned.flip_y ? s->h - 1 - ly : ly;
}

#if defined(ESP_PLATFORM) && defined(CONFIG_IDF_TARGET_ESP32P4)
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
/* FreeRTOS lazily pins any task that executes a PIE instruction to its current core. LVGL's SW draw unit always
 * dispatches the first task of a tile (background / card fill) to thread 0, while the LVGL refresh task runs on
 * Core 0: assign thread 0 to Core 1 so Core 1 blasts PIE fills in parallel while Core 0 walks widgets, and thread 1
 * to Core 0 to help once Core 0 waits. */
static atomic_int s_pie_next_core;
static _Thread_local int8_t s_pie_want = -1;

static inline bool pie_begin_fill(uint16_t color)
{
    if (s_pie_want < 0) {
        const BaseType_t aff = xTaskGetCoreID(NULL);
        s_pie_want = (aff == 0 || aff == 1) ? (int8_t)aff : (int8_t)((atomic_fetch_add(&s_pie_next_core, 1) + 1) & 1);
    }
    if (xPortGetCoreID() != s_pie_want) {
        return false;
    }
    const uint32_t two = (uint32_t)color | ((uint32_t)color << 16);
    const uint32_t vec[4] __attribute__((aligned(16))) = {two, two, two, two};
    /* Post-increment requires a writable address register, even at offset zero. With
     * the vector at the bottom of the stack an input-only operand can select sp. */
    const uint32_t *address = vec;
    __asm__ volatile("esp.vld.128.ip q0, %0, 0" : "+r"(address) : "m"(vec));
    return true;
}

static inline void fill16_q0(uint16_t *p, uint16_t color, int32_t n)
{
    if (n >= 16) {
        while (((uintptr_t)p & 15u)) {
            *p++ = color;
            --n;
        }
        for (; n >= 32; n -= 32) {
            __asm__ volatile(
                "esp.vst.128.ip q0, %0, 16\n"
                "esp.vst.128.ip q0, %0, 16\n"
                "esp.vst.128.ip q0, %0, 16\n"
                "esp.vst.128.ip q0, %0, 16\n"
                : "+r"(p) :: "memory");
        }
        for (; n >= 8; n -= 8) {
            __asm__ volatile("esp.vst.128.ip q0, %0, 16" : "+r"(p) :: "memory");
        }
    }
    while (n-- > 0) {
        *p++ = color;
    }
}
#endif

static IRAM_ATTR void fill16(uint16_t *p, uint16_t color, int32_t n)
{
    if (n > 0 && ((uintptr_t)p & 2)) {
        *p++ = color;
        --n;
    }
    uint32_t *p32 = (uint32_t *)p;
    const uint32_t two = (uint32_t)color | ((uint32_t)color << 16);
    int32_t words = n / 2;
    for (; words >= 8; words -= 8, p32 += 8) {
        p32[0] = two;
        p32[1] = two;
        p32[2] = two;
        p32[3] = two;
        p32[4] = two;
        p32[5] = two;
        p32[6] = two;
        p32[7] = two;
    }
    for (; words > 0; --words) {
        *p32++ = two;
    }
    if (n & 1) {
        p[n - 1] = color;
    }
}

/* Solid, opaque: write straight into the turned stripe, one contiguous run per screen column. */
static IRAM_ATTR void turned_fill(const stripe_t *s, const lv_area_t *a, uint16_t color)
{
    const int32_t first = LV_MIN(col_of(s, a->y1), col_of(s, a->y2));
    const int32_t n = lv_area_get_height(a), next = next_row(s);
    uint16_t *d = row_of(s, a->x1) + first;
#if defined(ESP_PLATFORM) && defined(CONFIG_IDF_TARGET_ESP32P4)
    if (n >= 16 && pie_begin_fill(color)) {
        for (int32_t x = a->x1; x <= a->x2; ++x, d += next) {
            fill16_q0(d, color, n);
        }
        return;
    }
#endif
    for (int32_t x = a->x1; x <= a->x2; ++x, d += next) {
        fill16(d, color, n);
    }
}

/* One RGB565 pixel `fg` (prepared) over `bg` at `mix` (1..254), exactly as LVGL's LV_COLOR_MIX_16_TO_16_PREPARED. */
static inline uint16_t mix16(uint32_t fg_prep, uint16_t bg, uint32_t mix)
{
    const uint32_t bg_prep = LV_COLOR_MIX_16_PREPARE(bg);
    const uint32_t res = (((((fg_prep) - bg_prep) * ((mix + 4) >> 3)) >> 5) + bg_prep) & 0x07E0F81Fu;
    return (uint16_t)((res >> 16) | res);
}

/* The colour fills LVGL's lv_draw_sw_blend_color_to_rgb565 does, done in the turned stripe itself: no copy to a tile
 * and back. Each screen column is one contiguous run of the stripe; the mask (upright, `mask_stride` a line) is read
 * down its column. Same arithmetic as LVGL's, so the same pixels. */
static IRAM_ATTR void turned_fill_blend(const stripe_t *s, const lv_area_t *a, lv_color_t color, lv_opa_t opa,
                                        const lv_opa_t *mask, int32_t mask_stride)
{
    const uint16_t color16 = lv_color_to_u16(color);
    const uint32_t fg_prep = LV_COLOR_MIX_16_PREPARE(color16);
    const int32_t h = lv_area_get_height(a);
    const int32_t step = s_turned.flip_y ? -1 : 1;
    const int32_t first = col_of(s, a->y1);
    if (!mask) {
        /* Opacity only: each pixel on its own, so a column's run is done from its low address up, two pixels a word.
         * Flat areas repeat the same background: the last pair and the last pixel are kept with their results. */
        const int32_t low = LV_MIN(first, first + step * (h - 1));
        uint16_t last_bg = (uint16_t)(row_of(s, a->x1)[low] - 1), last_res = 0;
        uint32_t last_pair = 0, last_pair_res = 0;
        bool have_pair = false;
#define OPA_PX(px)                                                               \
    do {                                                                         \
        const uint16_t bg_ = (px);                                               \
        if (bg_ != last_bg) {                                                    \
            last_bg = bg_;                                                       \
            last_res = bg_ == color16 ? bg_ : mix16(fg_prep, bg_, opa);          \
        }                                                                        \
        (px) = last_res;                                                         \
    } while (0)
        const int32_t next = next_row(s);
        uint16_t *column = row_of(s, a->x1) + low;
        for (int32_t x = a->x1; x <= a->x2; ++x, column += next) {
            uint16_t *d = column;
            int32_t n = h;
            if (n > 0 && ((uintptr_t)d & 2)) {
                OPA_PX(*d);
                ++d;
                --n;
            }
            uint32_t *d32 = (uint32_t *)d;
            for (int32_t k = 0; k < n / 2; ++k) {
                const uint32_t pair = d32[k];
                if (pair != last_pair || !have_pair) {
                    uint16_t lo = (uint16_t)pair, hi = (uint16_t)(pair >> 16);
                    OPA_PX(lo);
                    OPA_PX(hi);
                    last_pair = pair;
                    have_pair = true;
                    last_pair_res = (uint32_t)lo | ((uint32_t)hi << 16);
                }
                d32[k] = last_pair_res;
            }
            if (n & 1) {
                OPA_PX(d[n - 1]);
            }
        }
#undef OPA_PX
        return;
    }
    /* With a mask (text, anti-aliased edges): along the mask's own lines, so four mask bytes can be tested at once;
     * masks are mostly 0 or 255. Each pixel stands alone, so the order does not change the result. */
    const int32_t w = lv_area_get_width(a), next = next_row(s);
    uint16_t *line = row_of(s, a->x1) + first;
    for (int32_t i = 0; i < h; ++i, line += step, mask += mask_stride) {
        uint16_t *d = line;
        int32_t x = 0;
        if (opa >= LV_OPA_MAX) {
            for (; x < w && ((uintptr_t)(mask + x) & 3); ++x, d += next) {
                const uint32_t v = mask[x];
                if (v) {
                    *d = v >= LV_OPA_MAX ? color16 : mix16(fg_prep, *d, v);
                }
            }
            for (; x + 4 <= w; x += 4, d += 4 * next) {
                const uint32_t four = *(const uint32_t *)(mask + x);
                if (four == 0) {
                    continue;
                }
                if (four == 0xFFFFFFFFu) {
                    d[0] = color16;
                    d[next] = color16;
                    d[2 * next] = color16;
                    d[3 * next] = color16;
                    continue;
                }
                uint32_t m = four;
                uint16_t *dst = d;
                for (int32_t k = 0; k < 4; ++k, m >>= 8, dst += next) {
                    const uint32_t v = m & 0xFFu;
                    if (v) {
                        *dst = v >= LV_OPA_MAX ? color16 : mix16(fg_prep, *dst, v);
                    }
                }
            }
            for (; x < w; ++x, d += next) {
                const uint32_t v = mask[x];
                if (v) {
                    *d = v >= LV_OPA_MAX ? color16 : mix16(fg_prep, *d, v);
                }
            }
        } else {
            for (; x < w; ++x, d += next) {
                const uint32_t v = LV_OPA_MIX2(mask[x], opa);
                if (v) {
                    *d = mix16(fg_prep, *d, v);
                }
            }
        }
    }
}

/* An opaque RGB565 picture, no mask: copied straight into the turned stripe. `src` is the pixel at a->x1, a->y1. */
static void turned_copy(const stripe_t *s, const lv_area_t *a, const uint8_t *src, int32_t src_stride)
{
    const int32_t h = lv_area_get_height(a);
    const int32_t step = s_turned.flip_y ? -1 : 1;
    const int32_t first = col_of(s, a->y1);
    const int32_t next = next_row(s);
    uint16_t *column = row_of(s, a->x1) + first;
    for (int32_t x = a->x1; x <= a->x2; ++x, column += next) {
        uint16_t *d = column;
        const uint8_t *p = src + (size_t)(x - a->x1) * 2;
        for (int32_t i = 0; i < h; ++i, d += step, p += src_stride) {
            *d = *(const uint16_t *)p;
        }
    }
}

/* ---------------------------------------------------------------------------------------------- turned pictures */

#define PICTURES 12  /* three pages of keys, a message and its next, a screen each and the quick settings */
typedef struct {
    const uint8_t *data;
    int32_t w, h, stride;
    bool flip_y;        /* the order it was made in: each column runs the way the stripes do */
    bool flip_x;        /* ... and the columns are in the panel's order: rotation 90 keeps the last first */
} picture_t;
/* Made and forgotten in the LVGL task between frames, read by the drawing threads during one: no lock needed. */
static picture_t s_pictures[PICTURES];

/* The turned picture `src` points into, and the picture pixel (row, col) LVGL means by it. */
static const picture_t *picture_at(const void *src, int32_t *row, int32_t *col)
{
    const uint8_t *p = (const uint8_t *)src;
    for (int i = 0; i < PICTURES; ++i) {
        const picture_t *pic = &s_pictures[i];
        if (pic->data && p >= pic->data && p < pic->data + (size_t)pic->h * (size_t)pic->stride) {
            const size_t offset = (size_t)(p - pic->data);
            *row = (int32_t)(offset / (size_t)pic->stride);
            *col = (int32_t)(offset % (size_t)pic->stride) / 2;
            return pic;
        }
    }
    return NULL;
}

/* Column `col` of a turned picture: its pixels for rows 0..h-1, in the stripes' order. */
static inline const uint16_t *picture_column(const picture_t *pic, int32_t col)
{
    return (const uint16_t *)pic->data + (size_t)(pic->flip_x ? pic->w - 1 - col : col) * (size_t)pic->h;
}

bool turned_picture_make(void *data, int32_t w, int32_t h, int32_t stride)
{
    if (!s_turned.can_turn || !data || w <= 0 || h <= 0 || stride < w * 2) {
        return false;
    }
    uint16_t *columns = heap_caps_malloc((size_t)w * (size_t)h * 2, MALLOC_CAP_SPIRAM);
    if (!columns) {
        return false;
    }
    const bool flip_y = s_turned.flip_y, flip_x = s_turned.flip_x;
    for (int32_t y = 0; y < h; ++y) {
        const uint16_t *line = (const uint16_t *)((const uint8_t *)data + (size_t)y * (size_t)stride);
        uint16_t *to = columns + (flip_y ? h - 1 - y : y) + (flip_x ? (size_t)(w - 1) * (size_t)h : 0);
        const ptrdiff_t next = flip_x ? -h : h;
        for (int32_t x = 0; x < w; ++x, to += next) {
            *to = line[x];
        }
    }
    memcpy(data, columns, (size_t)w * (size_t)h * 2);
    heap_caps_free(columns);
    bool kept = false;
    for (int i = 0; i < PICTURES && !kept; ++i) {
        if (!s_pictures[i].data) {
            s_pictures[i] = (picture_t){.data = data, .w = w, .h = h, .stride = stride, .flip_y = flip_y, .flip_x = flip_x};
            kept = true;
        }
    }
    if (!kept) {  /* all in use: back as it was */
        uint16_t *lines = heap_caps_malloc((size_t)w * (size_t)h * 2, MALLOC_CAP_SPIRAM);
        if (lines) {
            for (int32_t x = 0; x < w; ++x) {
                const uint16_t *from = (const uint16_t *)data + (size_t)(flip_x ? w - 1 - x : x) * (size_t)h;
                for (int32_t y = 0; y < h; ++y) {
                    lines[(size_t)y * (size_t)w + (size_t)x] = from[flip_y ? h - 1 - y : y];
                }
            }
            for (int32_t y = h - 1; y >= 0; --y) {
                memmove((uint8_t *)data + (size_t)y * (size_t)stride, lines + (size_t)y * (size_t)w, (size_t)w * 2);
            }
            heap_caps_free(lines);
        }
    }
    return kept;
}

bool turned_picture_begin(void *data, int32_t w, int32_t h, int32_t stride)
{
    if (!s_turned.can_turn || !data || w <= 0 || h <= 0 || stride < w * 2) {
        return false;
    }
    for (int i = 0; i < PICTURES; ++i) {
        if (!s_pictures[i].data) {
            s_pictures[i] = (picture_t){.data = data, .w = w, .h = h, .stride = stride, .flip_y = s_turned.flip_y,
                                        .flip_x = s_turned.flip_x};
            return true;
        }
    }
    return false;
}

void turned_picture_put(void *data, const void *band, int32_t band_stride, int32_t y0, int32_t rows)
{
    const picture_t *pic = NULL;
    for (int i = 0; i < PICTURES && !pic; ++i) {
        pic = s_pictures[i].data == data ? &s_pictures[i] : NULL;
    }
    if (!pic || y0 < 0 || rows <= 0 || y0 + rows > pic->h) {
        return;
    }
    /* A column at a time: each takes `rows` pixels in a row, so the picture (in PSRAM) is written in runs. */
    for (int32_t x = 0; x < pic->w; ++x) {
        const uint8_t *from = (const uint8_t *)band + (size_t)x * 2;
        uint16_t *column = (uint16_t *)(uintptr_t)picture_column(pic, x);
        if (pic->flip_y) {
            uint16_t *to = column + (pic->h - 1 - y0);
            for (int32_t y = 0; y < rows; ++y, from += band_stride) {
                *to-- = *(const uint16_t *)from;
            }
        } else {
            uint16_t *to = column + y0;
            for (int32_t y = 0; y < rows; ++y, from += band_stride) {
                *to++ = *(const uint16_t *)from;
            }
        }
    }
}

bool turned_picture_known(const void *data)
{
    for (int i = 0; i < PICTURES; ++i) {
        if (data && s_pictures[i].data == data) {
            return true;
        }
    }
    return false;
}

void turned_picture_forget(const void *data)
{
    for (int i = 0; i < PICTURES; ++i) {
        if (s_pictures[i].data == data) {
            s_pictures[i].data = NULL;
        }
    }
}

/* Part of a turned picture, opaque: a memcpy per column. (row, col) is the picture pixel at a->x1, a->y1. */
static void turned_picture_copy(const stripe_t *s, const lv_area_t *a, const picture_t *pic, int32_t row, int32_t col)
{
    const int32_t n = lv_area_get_height(a);
    const int32_t next = next_row(s);
    /* The stripe's lowest address in each column: row a->y1 when its column runs down, else a->y2. */
    uint16_t *column = row_of(s, a->x1) + col_of(s, s_turned.flip_y ? a->y2 : a->y1);
    const int32_t from = pic->flip_y ? pic->h - 1 - (row + n - 1) : row;
    for (int32_t x = a->x1; x <= a->x2; ++x, column += next, ++col) {
        memcpy(column, picture_column(pic, col) + from, (size_t)n * 2);
    }
}

/* The same into an upright buffer (the stripes drawn upright, for the PPA to turn). */
static void upright_picture_copy(const lv_area_t *a, uint8_t *dest, int32_t dest_stride, const picture_t *pic,
                                 int32_t row, int32_t col)
{
    const int32_t w = lv_area_get_width(a), n = lv_area_get_height(a);
    for (int32_t x = 0; x < w; ++x) {
        const uint16_t *from = picture_column(pic, col + x);
        uint16_t *to = (uint16_t *)dest + x;
        for (int32_t y = 0; y < n; ++y, to += dest_stride / 2) {
            const int32_t r = row + y;
            *to = from[pic->flip_y ? pic->h - 1 - r : r];
        }
    }
}

/* Copies area `a` between the turned stripe and an upright tile (`a`'s width a line). */
static void tile_in(const stripe_t *s, const lv_area_t *a, uint16_t *tile)
{
    const int32_t w = lv_area_get_width(a), h = lv_area_get_height(a);
    const int32_t step = s_turned.flip_y ? -1 : 1;
    for (int32_t x = a->x1; x <= a->x2; ++x) {
        const uint16_t *from = row_of(s, x) + col_of(s, a->y1);
        uint16_t *to = tile + (x - a->x1);
        for (int32_t i = 0; i < h; ++i, from += step, to += w) {
            *to = *from;
        }
    }
}

static void tile_out(const stripe_t *s, const lv_area_t *a, const uint16_t *tile)
{
    const int32_t w = lv_area_get_width(a), h = lv_area_get_height(a);
    const int32_t step = s_turned.flip_y ? -1 : 1;
    for (int32_t x = a->x1; x <= a->x2; ++x) {
        uint16_t *to = row_of(s, x) + col_of(s, a->y1);
        const uint16_t *from = tile + (x - a->x1);
        for (int32_t i = 0; i < h; ++i, to += step, from += w) {
            *to = *from;
        }
    }
}

/* This drawing thread's tile, taken on its first blend and kept for good. */
static uint16_t *my_tile(void)
{
    static _Thread_local uint16_t *mine;
    if (!mine) {
        const int slot = atomic_fetch_add(&s_turned.tiles_taken, 1);
        mine = slot < TILE_SLOTS ? s_turned.tile[slot] : NULL;
    }
    return mine;
}

static bool is_turned(const lv_layer_t *layer)
{
    if (!s_turned.on || !layer->draw_buf) {
        return false;
    }
    const void *data = layer->draw_buf->data;
    return data == s_turned.buf[0] || data == s_turned.buf[1];
}

/* --------------------------------------------------------------------------------------------------- the handler */

static void blend(lv_draw_task_t *t, const lv_draw_sw_blend_dsc_t *dsc)
{
    lv_layer_t *layer = t->target_layer;
    lv_area_t area;
    if (!lv_area_intersect(&area, dsc->blend_area, &t->clip_area)) {
        return;
    }
    if (dsc->src_buf) {
        if (!lv_area_intersect(&area, &area, dsc->src_area)) {
            return;
        }
        if (dsc->mask_area && !lv_area_intersect(&area, &area, dsc->mask_area)) {
            return;
        }
    }

    lv_area_t relative = area;
    lv_area_move(&relative, -layer->buf_area.x1, -layer->buf_area.y1);

    if (dsc->src_buf && dsc->src_color_format == LV_COLOR_FORMAT_RGB565) {
        /* A turned picture (turned_picture_make): only drawn opaque, as a whole, so the mask and opacity are not read. */
        const uint8_t *src = (const uint8_t *)dsc->src_buf + dsc->src_stride * (uint32_t)(area.y1 - dsc->src_area->y1) +
                             (size_t)(area.x1 - dsc->src_area->x1) * 2;
        int32_t row = 0, col = 0;
        const picture_t *pic = picture_at(src, &row, &col);
        if (pic) {
            if (is_turned(layer)) {
                const stripe_t stripe = {
                    .base = (uint16_t *)layer->draw_buf->data,
                    .x0 = layer->buf_area.x1,
                    .y0 = layer->buf_area.y1,
                    .w = lv_area_get_width(&layer->buf_area),
                    .h = lv_area_get_height(&layer->buf_area),
                };
                turned_picture_copy(&stripe, &area, pic, row, col);
            } else {
                upright_picture_copy(&area, lv_draw_layer_go_to_xy(layer, relative.x1, relative.y1),
                                     (int32_t)layer->draw_buf->header.stride, pic, row, col);
            }
            return;
        }
    }

    if (!is_turned(layer)) {
        void *dest = lv_draw_layer_go_to_xy(layer, relative.x1, relative.y1);
        blend_rgb565(dsc, &area, dest, (int32_t)layer->draw_buf->header.stride, &relative);
        return;
    }

    const stripe_t stripe = {
        .base = (uint16_t *)layer->draw_buf->data,
        .x0 = layer->buf_area.x1,
        .y0 = layer->buf_area.y1,
        .w = lv_area_get_width(&layer->buf_area),
        .h = lv_area_get_height(&layer->buf_area),
    };
    const bool no_mask = dsc->mask_buf == NULL || dsc->mask_res == LV_DRAW_SW_MASK_RES_FULL_COVER;

    if (dsc->src_buf == NULL && no_mask && dsc->opa >= LV_OPA_MAX) {
        turned_fill(&stripe, &area, lv_color_to_u16(dsc->color));
        return;
    }
    if (dsc->src_buf == NULL) {  /* text, rounded corners, see-through fills */
        const lv_opa_t *mask = NULL;
        int32_t mask_stride = 0;
        if (!no_mask) {
            mask_stride = dsc->mask_stride ? dsc->mask_stride : lv_area_get_width(dsc->mask_area);
            mask = dsc->mask_buf + mask_stride * (area.y1 - dsc->mask_area->y1) + (area.x1 - dsc->mask_area->x1);
        }
        turned_fill_blend(&stripe, &area, dsc->color, dsc->opa, mask, mask_stride);
        return;
    }
    if (dsc->src_color_format == LV_COLOR_FORMAT_RGB565 && no_mask && dsc->opa >= LV_OPA_MAX &&
        dsc->blend_mode == LV_BLEND_MODE_NORMAL) {
        const uint8_t *src = (const uint8_t *)dsc->src_buf + dsc->src_stride * (uint32_t)(area.y1 - dsc->src_area->y1) +
                             (size_t)(area.x1 - dsc->src_area->x1) * 2;
        turned_copy(&stripe, &area, src, (int32_t)dsc->src_stride);
        return;
    }

    uint16_t *tile = my_tile();
    if (!tile) {
        ESP_LOGE(TAG, "no tile for this drawing thread");
        return;
    }
    /* An opaque RGB565 picture replaces what is under it: nothing to read first. */
    const bool replaces = dsc->src_buf && dsc->src_color_format == LV_COLOR_FORMAT_RGB565 && no_mask &&
                          dsc->opa >= LV_OPA_MAX && dsc->blend_mode == LV_BLEND_MODE_NORMAL;
    const int32_t w = lv_area_get_width(&area);
    const int32_t lines = LV_MAX(1, TILE_PX / w);
    for (int32_t y = area.y1; y <= area.y2; y += lines) {
        const lv_area_t part = {area.x1, y, area.x2, LV_MIN(area.y2, y + lines - 1)};
        const lv_area_t in_tile = {0, 0, w - 1, part.y2 - part.y1};
        if (!replaces) {
            tile_in(&stripe, &part, tile);
        }
        blend_rgb565(dsc, &part, tile, w * (int32_t)sizeof(uint16_t), &in_tile);
        tile_out(&stripe, &part, tile);
    }
}

/* ------------------------------------------------------------------------------------- turned rounded rectangles */

/* LVGL's lv_draw_sw_fill draws rounded rectangles one 1-pixel horizontal row at a time with a radius mask, allocating
 * a mask buffer per rect and scattering writes across every column of the turned stripe (42 h=1 rows per key = 1,176
 * scattered rows on 7x4 keys). Wrapping lv_draw_sw_fill lets the SW draw threads run opaque solid rounded fills
 * directly column-by-column in the turned stripe in parallel with Core 0's widget walk, using a cached quarter-circle
 * mask generated once per radius by LVGL's own radius mask so pixels match LVGL bit-for-bit with zero per-rect allocs. */
#define RRECT_MAX_R    64
#define RRECT_CACHE_N  16
#define RRECT_AA_MAX   512

typedef struct {
    uint8_t r;
    uint8_t skip[RRECT_MAX_R];
    uint8_t solid[RRECT_MAX_R];
    uint16_t off[RRECT_MAX_R];
    uint8_t aa[RRECT_AA_MAX];
} rrect_corner_t;

EXT_RAM_BSS_ATTR static rrect_corner_t s_rrect_cache[RRECT_CACHE_N];
static atomic_int s_rrect_count;
static atomic_flag s_rrect_lock = ATOMIC_FLAG_INIT;

static const rrect_corner_t *rrect_corner_get(int32_t r)
{
    if (r < 1 || r > RRECT_MAX_R) {
        return NULL;
    }
    const int n0 = atomic_load_explicit(&s_rrect_count, memory_order_acquire);
    for (int i = 0; i < n0; ++i) {
        if (s_rrect_cache[i].r == (uint8_t)r) {
            return &s_rrect_cache[i];
        }
    }
    while (atomic_flag_test_and_set_explicit(&s_rrect_lock, memory_order_acquire)) {
    }
    const int n = atomic_load_explicit(&s_rrect_count, memory_order_relaxed);
    for (int i = 0; i < n; ++i) {
        if (s_rrect_cache[i].r == (uint8_t)r) {
            atomic_flag_clear_explicit(&s_rrect_lock, memory_order_release);
            return &s_rrect_cache[i];
        }
    }
    if (n >= RRECT_CACHE_N) {
        atomic_flag_clear_explicit(&s_rrect_lock, memory_order_release);
        return NULL;
    }
    uint8_t *grid = lv_malloc((size_t)r * (size_t)r);
    if (!grid) {
        atomic_flag_clear_explicit(&s_rrect_lock, memory_order_release);
        return NULL;
    }
    const lv_area_t rect = {0, 0, 2 * r, 2 * r};
    lv_draw_sw_mask_radius_param_t param;
    lv_draw_sw_mask_radius_init(&param, &rect, r, false);
    void *masks[2] = {&param, NULL};
    for (int32_t dy = 0; dy < r; ++dy) {
        uint8_t *row = grid + dy * r;
        memset(row, LV_OPA_COVER, (size_t)r);
        lv_draw_sw_mask_apply(masks, row, 0, dy, r);
    }
    lv_draw_sw_mask_free_param(&param);

    rrect_corner_t *c = &s_rrect_cache[n];
    uint16_t used = 0;
    for (int32_t dx = 0; dx < r; ++dx) {
        int32_t sk = 0;
        while (sk < r && grid[sk * r + dx] == 0) {
            ++sk;
        }
        int32_t so = r;
        while (so > sk && grid[(so - 1) * r + dx] >= LV_OPA_MAX) {
            --so;
        }
        const uint16_t len = (uint16_t)(so - sk);
        if ((uint32_t)used + len > RRECT_AA_MAX) {
            lv_free(grid);
            atomic_flag_clear_explicit(&s_rrect_lock, memory_order_release);
            return NULL;
        }
        c->skip[dx] = (uint8_t)sk;
        c->solid[dx] = (uint8_t)so;
        c->off[dx] = used;
        for (int32_t dy = sk; dy < so; ++dy) {
            c->aa[used++] = grid[dy * r + dx];
        }
    }
    lv_free(grid);
    c->r = (uint8_t)r;
    atomic_store_explicit(&s_rrect_count, n + 1, memory_order_release);
    atomic_flag_clear_explicit(&s_rrect_lock, memory_order_release);
    return c;
}

static IRAM_ATTR void turned_rrect_fill(const stripe_t *s, const lv_area_t *bg, const lv_area_t *clip,
                                        const rrect_corner_t *c, lv_color_t color)
{
    const uint16_t color16 = lv_color_to_u16(color);
    const uint32_t fg_prep = LV_COLOR_MIX_16_PREPARE(color16);
    const int32_t r = c->r;
    const int32_t x1 = bg->x1, y1 = bg->y1, x2 = bg->x2, y2 = bg->y2;
    const int32_t cx1 = clip->x1, cy1 = clip->y1, cx2 = clip->x2, cy2 = clip->y2;
    const int32_t next = next_row(s);
    const int32_t full_c1 = col_of(s, cy1), full_c2 = col_of(s, cy2);
    const int32_t full_low = LV_MIN(full_c1, full_c2), full_n = cy2 - cy1 + 1;
    uint16_t *col = row_of(s, cx1);
#if defined(ESP_PLATFORM) && defined(CONFIG_IDF_TARGET_ESP32P4)
    const bool use_pie = full_n >= 16 && pie_begin_fill(color16);
#endif

    for (int32_t x = cx1; x <= cx2; ++x, col += next) {
        int32_t dx;
        if (x < x1 + r) {
            dx = x - x1;
        } else if (x > x2 - r) {
            dx = x2 - x;
        } else {
#if defined(ESP_PLATFORM) && defined(CONFIG_IDF_TARGET_ESP32P4)
            if (use_pie) {
                fill16_q0(col + full_low, color16, full_n);
            } else
#endif
            fill16(col + full_low, color16, full_n);
            continue;
        }
        const int32_t sk = c->skip[dx];
        const int32_t so = c->solid[dx];
        const uint8_t *aa = c->aa + c->off[dx];

        const int32_t sy1 = LV_MAX(cy1, y1 + so);
        const int32_t sy2 = LV_MIN(cy2, y2 - so);
        if (sy1 <= sy2) {
            const int32_t c1 = col_of(s, sy1), c2 = col_of(s, sy2);
#if defined(ESP_PLATFORM) && defined(CONFIG_IDF_TARGET_ESP32P4)
            if (use_pie) {
                fill16_q0(col + LV_MIN(c1, c2), color16, sy2 - sy1 + 1);
            } else
#endif
            fill16(col + LV_MIN(c1, c2), color16, sy2 - sy1 + 1);
        }

        if (so > sk) {
            const int32_t td1 = LV_MAX(sk, cy1 - y1);
            const int32_t td2 = LV_MIN(so - 1, cy2 - y1);
            for (int32_t dy = td1; dy <= td2; ++dy) {
                const uint32_t a = aa[dy - sk];
                if (a) {
                    uint16_t *p = col + col_of(s, y1 + dy);
                    *p = a >= LV_OPA_MAX ? color16 : mix16(fg_prep, *p, a);
                }
            }
            const int32_t bd1 = LV_MAX(sk, y2 - cy2);
            const int32_t bd2 = LV_MIN(so - 1, y2 - cy1);
            for (int32_t dy = bd1; dy <= bd2; ++dy) {
                const uint32_t a = aa[dy - sk];
                if (a) {
                    uint16_t *p = col + col_of(s, y2 - dy);
                    *p = a >= LV_OPA_MAX ? color16 : mix16(fg_prep, *p, a);
                }
            }
        }
    }
}

/* A long title crosses several tiles. Keep LVGL's own kerning, glyph selection and offsets, but only
 * walk the UTF-8 and look up the glyphs once, when the line changes. Never retain scratch bitmaps. */
static void remember_glyph(lv_draw_task_t *task, lv_draw_glyph_dsc_t *glyph,
                           lv_draw_fill_dsc_t *fill, const lv_area_t *area)
{
    (void)fill;
    (void)area;
    bsp_label_run_t *run = ((lv_draw_label_dsc_t *)task->draw_dsc)->base.user_data;
    if (run->count < 0 || run->count >= (int)(sizeof(run->glyphs) / sizeof(run->glyphs[0])) ||
        !glyph || !glyph->g || glyph->format != LV_FONT_GLYPH_FORMAT_A8 ||
        !glyph->g->resolved_font || !glyph->g->resolved_font->static_bitmap) {
        run->count = -1;
        return;
    }
    const uint8_t *mask = lv_font_get_glyph_static_bitmap(glyph->g);
    if (!mask) {
        run->count = -1;
        return;
    }
    const lv_area_t *a = glyph->letter_coords;
    run->glyphs[run->count++] = (bsp_run_glyph_t){
        .mask = mask, .x = a->x1, .y = a->y1, .w = glyph->g->box_w, .h = glyph->g->box_h,
        .stride = glyph->g->stride ? glyph->g->stride : glyph->g->box_w,
    };
}

void bsp_prepare_label_run(bsp_label_run_t *run, const lv_draw_label_dsc_t *label, int32_t w, int32_t h)
{
    run->count = 0;
    run->color = label->color;
    lv_draw_label_dsc_t dsc = *label;
    dsc.base.user_data = run;
    lv_draw_task_t task = {.clip_area = {0, 0, w - 1, h - 1}, .draw_dsc = &dsc};
    lv_draw_label_iterate_characters(&task, &dsc, &task.clip_area, remember_glyph);
}

enum { TEXT_ROW_ID = 0x54335257 };

/* One task per visible row in a tile, including its gutters. Only submit it when all the
 * resources needed by the worker are ready. The corner cache never evicts an entry. */
bool bsp_draw_text_row(lv_layer_t *layer, bsp_text_row_t *row, lv_color_t background)
{
    if (!is_turned(layer) || layer->opa != LV_OPA_COVER ||
        !rrect_corner_get(row->radius) || (row->dot_radius && !rrect_corner_get(row->dot_radius))) return false;
    lv_draw_fill_dsc_t fill;
    lv_draw_fill_dsc_init(&fill);
    fill.color = background;
    fill.base.id1 = TEXT_ROW_ID;
    fill.base.user_data = row;
    lv_draw_fill(layer, &fill, &layer->_clip_area);
    return true;
}

static void draw_run(const stripe_t *stripe, const lv_area_t *clip, const bsp_label_run_t *run)
{
    if (!lv_area_is_on(clip, &run->box)) return;
    for (int i = 0; i < run->count; ++i) {
        const bsp_run_glyph_t *g = &run->glyphs[i];
        const int32_t x = run->box.x1 + g->x, y = run->box.y1 + g->y;
        const lv_area_t box = {x, y, x + g->w - 1, y + g->h - 1};
        lv_area_t part;
        if (!lv_area_intersect(&part, clip, &box)) continue;
        const uint8_t *mask = g->mask + (part.y1 - y) * g->stride + part.x1 - x;
        turned_fill_blend(stripe, &part, run->color, LV_OPA_COVER, mask, g->stride);
    }
}

static void draw_text_row(lv_draw_task_t *task, const bsp_text_row_t *row, lv_color_t background)
{
    const lv_layer_t *layer = task->target_layer;
    const stripe_t stripe = {
        .base = (uint16_t *)layer->draw_buf->data, .x0 = layer->buf_area.x1, .y0 = layer->buf_area.y1,
        .w = lv_area_get_width(&layer->buf_area), .h = lv_area_get_height(&layer->buf_area),
    };
    const lv_area_t *clip = &task->clip_area, *card = &row->card;
    /* Only the corners need a background under the card's antialiasing. */
    const int32_t left = card->x1 + row->radius, right = card->x2 - row->radius;
    const lv_area_t gutters[] = {
        {clip->x1, clip->y1, left - 1, clip->y2}, {right + 1, clip->y1, clip->x2, clip->y2},
        {left, clip->y1, right, card->y1 - 1}, {left, card->y2 + 1, right, clip->y2},
    };
    lv_area_t part;
    for (int i = 0; i < 4; ++i) {
        if (lv_area_intersect(&part, clip, &gutters[i])) turned_fill(&stripe, &part, lv_color_to_u16(background));
    }
    if (!lv_area_intersect(&part, clip, card)) return;
    turned_rrect_fill(&stripe, card, &part, rrect_corner_get(row->radius), row->card_color);
    for (unsigned i = 0; i < sizeof(row->labels) / sizeof(row->labels[0]); ++i) {
        draw_run(&stripe, &part, &row->labels[i]);
    }
    if (row->dot_radius && lv_area_intersect(&part, clip, &row->dot)) {
        turned_rrect_fill(&stripe, &row->dot, &part, rrect_corner_get(row->dot_radius), row->dot_color);
    }
}

extern void __real_lv_draw_sw_fill(lv_draw_task_t *t, lv_draw_fill_dsc_t *dsc, const lv_area_t *coords);

void __wrap_lv_draw_sw_fill(lv_draw_task_t *t, lv_draw_fill_dsc_t *dsc, const lv_area_t *coords)
{
    if (dsc->base.id1 == TEXT_ROW_ID && dsc->base.user_data) {
        draw_text_row(t, dsc->base.user_data, dsc->color);
        return;
    }
    if (s_turned.on && dsc->radius > 0 && dsc->grad.dir == LV_GRAD_DIR_NONE && dsc->opa >= LV_OPA_MAX &&
        t->opa >= LV_OPA_MAX && t->target_layer && is_turned(t->target_layer)) {
        const int32_t w = lv_area_get_width(coords), h = lv_area_get_height(coords);
        const int32_t rout = LV_MIN(dsc->radius, LV_MIN(w, h) >> 1);
        const rrect_corner_t *c = rrect_corner_get(rout);
        if (c) {
            lv_layer_t *layer = t->target_layer;
            lv_area_t clip;
            if (lv_area_intersect(&clip, coords, &t->clip_area) &&
                lv_area_intersect(&clip, &clip, &layer->buf_area)) {
                const stripe_t stripe = {
                    .base = (uint16_t *)layer->draw_buf->data,
                    .x0 = layer->buf_area.x1,
                    .y0 = layer->buf_area.y1,
                    .w = lv_area_get_width(&layer->buf_area),
                    .h = lv_area_get_height(&layer->buf_area),
                };
                turned_rrect_fill(&stripe, coords, &clip, c, dsc->color);
            }
            return;
        }
    }
    __real_lv_draw_sw_fill(t, dsc, coords);
}

/* ----------------------------------------------------------------------------------------------------- control */

void turned_draw_start(lv_display_t *display)
{
    turned_t *s = &s_turned;
    s->display = display;
    s->buf[0] = display->buf_1 ? display->buf_1->data : NULL;
    s->buf[1] = display->buf_2 ? display->buf_2->data : NULL;
    const lv_display_rotation_t rotation = lv_display_get_rotation(display);
    s->can_turn = rotation == LV_DISPLAY_ROTATION_90 || rotation == LV_DISPLAY_ROTATION_270;
    s->flip_x = rotation == LV_DISPLAY_ROTATION_90;
    s->flip_y = rotation == LV_DISPLAY_ROTATION_270;

    for (int i = 0; i < TILE_SLOTS && s->can_turn; ++i) {
        if (s->tile[i]) {
            continue;
        }
        const size_t bytes = TILE_PX * sizeof(uint16_t);
        /* Two tiles in fast internal RAM for the two drawing threads; the spares can live in PSRAM. */
        s->tile[i] = heap_caps_aligned_calloc(4, 1, bytes, i < 2 ? MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT : MALLOC_CAP_SPIRAM);
        if (!s->tile[i]) {
            s->tile[i] = heap_caps_aligned_calloc(4, 1, bytes, MALLOC_CAP_SPIRAM);
        }
        if (!s->tile[i]) {
            ESP_LOGE(TAG, "no memory for tiles: stripes stay upright");
            s->can_turn = false;
        }
    }

    static lv_draw_sw_custom_blend_handler_t handler = {.dest_cf = LV_COLOR_FORMAT_RGB565, .handler = blend};
    if (s->can_turn && lv_draw_sw_register_blend_handler(&handler)) {
        s->on = true;
    } else {
        s->can_turn = false;
    }
    ESP_LOGI(TAG, "stripes %s", s->on ? "drawn turned" : "drawn upright");
}

bool turned_draw_on(void)
{
    return s_turned.on;
}

void turned_draw_set_rotation(lv_display_rotation_t rotation)
{
    turned_t *s = &s_turned;
    s->can_turn = rotation == LV_DISPLAY_ROTATION_90 || rotation == LV_DISPLAY_ROTATION_270;
    s->flip_x = rotation == LV_DISPLAY_ROTATION_90;
    s->flip_y = rotation == LV_DISPLAY_ROTATION_270;
    memset(s_pictures, 0, sizeof(s_pictures));
}

void turned_draw_set(bool on)
{
    s_turned.on = on && s_turned.can_turn;
}
