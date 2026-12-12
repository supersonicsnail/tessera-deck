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

#include <stdatomic.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "lvgl_private.h"
#include "src/draw/sw/blend/lv_draw_sw_blend_private.h"
#include "src/draw/sw/blend/lv_draw_sw_blend_to_rgb565.h"

static const char *TAG = "turned";

/* Upright tile per drawing thread: 8192 pixels is at least 6 full-width lines. Two threads draw (LV_DRAW_SW_DRAW_UNIT_CNT);
 * the spare slots only matter if that grows. Threads are told apart by a thread-local pointer: LVGL 9.6 does not fill in
 * a task's draw_unit. */
#define TILE_PX     8192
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

static void fill16(uint16_t *p, uint16_t color, int32_t n)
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
static void turned_fill(const stripe_t *s, const lv_area_t *a, uint16_t color)
{
    const int32_t first = LV_MIN(col_of(s, a->y1), col_of(s, a->y2));
    const int32_t n = lv_area_get_height(a), next = next_row(s);
    uint16_t *d = row_of(s, a->x1) + first;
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
static void turned_fill_blend(const stripe_t *s, const lv_area_t *a, lv_color_t color, lv_opa_t opa,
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
                for (int32_t k = 0; k < 4; ++k) {
                    const uint32_t v = mask[x + k];
                    if (v) {
                        d[k * next] = v >= LV_OPA_MAX ? color16 : mix16(fg_prep, d[k * next], v);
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

#define PICTURES 4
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

void turned_draw_set(bool on)
{
    s_turned.on = on && s_turned.can_turn;
}
