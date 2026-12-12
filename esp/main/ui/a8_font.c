/*
 * 4-bit icon fonts drawn without decoding every glyph on every frame.
 *
 * LVGL's software renderer takes a glyph straight from the font when the font has static bitmaps of 8 bits a pixel
 * (lv_draw_sw_letter.c). A 4-bit glyph is instead unpacked into a scratch buffer for every letter drawn: for a page of
 * 28 key icons (60 px Lucide glyphs) that was about a tenth of the drawing work, and more of a page change.
 *
 * a8_font() makes a copy of such a font that reports its glyphs as 8-bit and hands out each one unpacked, decoded the
 * first time it is drawn and kept in PSRAM. The bytes are the ones LVGL's own unpacking makes (the same 0..15 -> 0..255
 * table), so every pixel stays the same; only the font is 8-bit now, and twice the flash it would take is not spent.
 * Two drawing threads may ask for the same glyph at once: both decode it, one copy is kept.
 */
#include "a8_font.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "lvgl_private.h"

/* LVGL's own table (lv_font_fmt_txt.c): a 4-bit level to an 8-bit opacity. */
static const uint8_t opa4[16] = {0, 17, 34, 51, 68, 85, 102, 119, 136, 153, 170, 187, 204, 221, 238, 255};

typedef struct {
    lv_font_t font;            /* the copy LVGL draws with; first, so a font pointer is a pointer to this */
    const lv_font_t *source;
    uint32_t glyphs;           /* glyph ids are below this */
    int32_t scale_num;         /* 256 = 1:1; target_px * 256 / base_px */
    int32_t base_px, target_px;
    _Atomic(uint8_t *) *decoded;
} a8_t;

static uint8_t *alloc_buf(size_t bytes)
{
    uint8_t *p = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return p ? p : malloc(bytes);
}

static uint8_t *resample_a8(const uint8_t *src, int32_t sw, int32_t sh, int32_t dw, int32_t dh)
{
    uint8_t *dst = alloc_buf((size_t)dw * (size_t)dh);
    if (!dst) {
        return NULL;
    }
    if (dw < sw || dh < sh) {
        /* Downscale: exact area-box average in fixed point (scale 256 per pixel). */
        for (int32_t dy = 0; dy < dh; ++dy) {
            const int32_t sy0 = (dy * sh << 8) / dh;
            const int32_t sy1 = ((dy + 1) * sh << 8) / dh;
            const int32_t yf = sy0 >> 8;
            const int32_t yt = LV_MIN(sh - 1, (sy1 - 1) >> 8);
            for (int32_t dx = 0; dx < dw; ++dx) {
                const int32_t sx0 = (dx * sw << 8) / dw;
                const int32_t sx1 = ((dx + 1) * sw << 8) / dw;
                const int32_t xf = sx0 >> 8;
                const int32_t xt = LV_MIN(sw - 1, (sx1 - 1) >> 8);
                uint32_t acc = 0, wsum = 0;
                for (int32_t sy = yf; sy <= yt; ++sy) {
                    const int32_t wy = LV_MIN((sy + 1) << 8, sy1) - LV_MAX(sy << 8, sy0);
                    const uint8_t *row = src + (size_t)sy * (size_t)sw;
                    for (int32_t sx = xf; sx <= xt; ++sx) {
                        const int32_t wx = LV_MIN((sx + 1) << 8, sx1) - LV_MAX(sx << 8, sx0);
                        const uint32_t w = (uint32_t)(wx * wy);
                        acc += w * row[sx];
                        wsum += w;
                    }
                }
                dst[(size_t)dy * (size_t)dw + (size_t)dx] = wsum ? (uint8_t)((acc + wsum / 2) / wsum) : 0;
            }
        }
        return dst;
    }
    /* Upscale: bilinear interpolation mapped pixel-center to pixel-center. */
    for (int32_t dy = 0; dy < dh; ++dy) {
        const int32_t sy_fp = (((dy << 1) + 1) * sh << 7) / dh - 128;
        const int32_t sy0 = LV_CLAMP(0, sy_fp >> 8, sh - 1);
        const int32_t sy1 = LV_MIN(sy0 + 1, sh - 1);
        const int32_t fy = sy_fp < 0 ? 0 : (sy0 == sy1 ? 0 : (sy_fp & 0xFF));
        const uint8_t *r0 = src + (size_t)sy0 * (size_t)sw;
        const uint8_t *r1 = src + (size_t)sy1 * (size_t)sw;
        uint8_t *out_row = dst + (size_t)dy * (size_t)dw;
        for (int32_t dx = 0; dx < dw; ++dx) {
            const int32_t sx_fp = (((dx << 1) + 1) * sw << 7) / dw - 128;
            const int32_t sx0 = LV_CLAMP(0, sx_fp >> 8, sw - 1);
            const int32_t sx1 = LV_MIN(sx0 + 1, sw - 1);
            const int32_t fx = sx_fp < 0 ? 0 : (sx0 == sx1 ? 0 : (sx_fp & 0xFF));
            const uint32_t top = (uint32_t)r0[sx0] * (uint32_t)(256 - fx) + (uint32_t)r0[sx1] * (uint32_t)fx;
            const uint32_t bot = (uint32_t)r1[sx0] * (uint32_t)(256 - fx) + (uint32_t)r1[sx1] * (uint32_t)fx;
            out_row[dx] = (uint8_t)((top * (uint32_t)(256 - fy) + bot * (uint32_t)fy + 32768u) >> 16);
        }
    }
    return dst;
}

static uint8_t *decode(const a8_t *a8, uint32_t gid)
{
    const lv_font_fmt_txt_dsc_t *fdsc = (const lv_font_fmt_txt_dsc_t *)a8->source->dsc;
    const lv_font_fmt_txt_glyph_dsc_t *g = &fdsc->glyph_dsc[gid];
    const int32_t w = g->box_w, h = g->box_h;
    if (w <= 0 || h <= 0) {
        return NULL;
    }
    uint8_t *out = alloc_buf((size_t)w * (size_t)h);
    if (!out) {
        return NULL;
    }
    /* As lv_font_get_bitmap_fmt_txt does for 4 bpp without a stride: rows are packed one after the other, so an odd
     * row ends in the middle of a byte and the next row starts with its low nibble. */
    const uint8_t *in = fdsc->glyph_bitmap + g->bitmap_index;
    uint8_t *row = out, cur = 0;
    int shift = 8;
    for (int32_t y = 0; y < h; ++y, row += w) {
        int32_t x = 0;
        if (shift == 4) {
            row[x++] = opa4[cur & 0xF];
            shift = 8;
        }
        for (; x + 1 < w; x += 2) {
            cur = *in++;
            row[x] = opa4[cur >> 4];
            row[x + 1] = opa4[cur & 0xF];
        }
        if (x < w) {
            cur = *in++;
            row[x] = opa4[cur >> 4];
            shift = 4;
        }
    }
    if (a8->scale_num == 256) {
        return out;
    }
    const int32_t dw = LV_MAX(1, (w * a8->scale_num + 128) >> 8);
    const int32_t dh = LV_MAX(1, (h * a8->scale_num + 128) >> 8);
    uint8_t *scaled = resample_a8(out, w, h, dw, dh);
    heap_caps_free(out);
    return scaled;
}

static const uint8_t *glyph(const a8_t *a8, uint32_t gid)
{
    if (gid == 0 || gid >= a8->glyphs) {
        return NULL;
    }
    uint8_t *have = atomic_load_explicit(&a8->decoded[gid], memory_order_acquire);
    if (have) {
        return have;
    }
    uint8_t *made = decode(a8, gid);
    if (!made) {
        return NULL;
    }
    uint8_t *expected = NULL;
    if (!atomic_compare_exchange_strong_explicit(&a8->decoded[gid], &expected, made, memory_order_acq_rel,
                                                 memory_order_acquire)) {
        heap_caps_free(made);  /* the other thread was first: same bytes */
        return expected;
    }
    return made;
}

static bool get_dsc(const lv_font_t *font, lv_font_glyph_dsc_t *out, uint32_t letter, uint32_t next)
{
    const a8_t *a8 = (const a8_t *)font;
    if (!lv_font_get_glyph_dsc_fmt_txt(a8->source, out, letter, next)) {
        return false;
    }
    if (a8->scale_num != 256) {
        const int32_t s = a8->scale_num;
        out->adv_w = (uint16_t)(((uint32_t)out->adv_w * (uint32_t)s + 128u) >> 8);
        out->box_w = out->box_w ? (uint16_t)LV_MAX(1, (out->box_w * s + 128) >> 8) : 0;
        out->box_h = out->box_h ? (uint16_t)LV_MAX(1, (out->box_h * s + 128) >> 8) : 0;
        out->ofs_x = (int16_t)((out->ofs_x * s + (out->ofs_x >= 0 ? 128 : -128)) / 256);
        out->ofs_y = (int16_t)((out->ofs_y * s + (out->ofs_y >= 0 ? 128 : -128)) / 256);
    }
    out->format = LV_FONT_GLYPH_FORMAT_A8;
    out->stride = 0;  /* the kept glyph is packed, box_w bytes a line */
    out->resolved_font = font;
    return true;
}

static const void *get_bitmap(lv_font_glyph_dsc_t *g, lv_draw_buf_t *draw_buf)
{
    const a8_t *a8 = (const a8_t *)g->resolved_font;
    const uint8_t *bitmap = glyph(a8, g->gid.index);
    if (!bitmap) {
        return NULL;
    }
    if (g->req_raw_bitmap) {
        return bitmap;
    }
    /* Asked for a buffer of its own (a path that does not take static bitmaps): copied into it. */
    if (!draw_buf || g->box_w == 0 || g->box_h == 0) {
        return NULL;
    }
    const uint32_t stride = lv_draw_buf_width_to_stride(g->box_w, LV_COLOR_FORMAT_A8);
    uint8_t *to = draw_buf->data;
    for (int32_t y = 0; y < g->box_h; ++y, to += stride, bitmap += g->box_w) {
        memcpy(to, bitmap, g->box_w);
    }
    lv_draw_buf_flush_cache(draw_buf, NULL);
    return draw_buf;
}

#define SCALED_CACHE_MAX 16
static a8_t *s_cache[SCALED_CACHE_MAX];
static int s_cache_n;

const lv_font_t *a8_font_scaled(const lv_font_t *font, int32_t base_px, int32_t target_px)
{
    if (!font || font->get_glyph_dsc != lv_font_get_glyph_dsc_fmt_txt || font->get_glyph_bitmap != lv_font_get_bitmap_fmt_txt) {
        return font;
    }
    const lv_font_fmt_txt_dsc_t *fdsc = (const lv_font_fmt_txt_dsc_t *)font->dsc;
    if (fdsc->bpp != 4 || fdsc->bitmap_format != LV_FONT_FMT_TXT_PLAIN || fdsc->stride != 0) {
        return font;
    }
    if (base_px <= 0 || target_px <= 0) {
        base_px = target_px = 60;
    }
    for (int i = 0; i < s_cache_n; ++i) {
        if (s_cache[i]->source == font && s_cache[i]->base_px == base_px && s_cache[i]->target_px == target_px) {
            return &s_cache[i]->font;
        }
    }
    uint32_t glyphs = 1;
    for (uint32_t i = 0; i < fdsc->cmap_num; ++i) {
        const lv_font_fmt_txt_cmap_t *cmap = &fdsc->cmaps[i];
        const uint32_t count = cmap->list_length > cmap->range_length ? cmap->list_length : cmap->range_length;
        if (cmap->glyph_id_start + count + 1 > glyphs) {
            glyphs = cmap->glyph_id_start + count + 1;
        }
    }
    a8_t *a8 = calloc(1, sizeof(*a8));
    _Atomic(uint8_t *) *decoded = calloc(glyphs, sizeof(*decoded));
    if (!a8 || !decoded) {
        free(a8);
        free(decoded);
        return font;
    }
    const int32_t scale_num = target_px == base_px ? 256 : (target_px * 256 / base_px);
    a8->font = *font;
    a8->font.get_glyph_dsc = get_dsc;
    a8->font.get_glyph_bitmap = get_bitmap;
    a8->font.static_bitmap = 1;
    if (scale_num != 256) {
        a8->font.line_height = LV_MAX(1, (font->line_height * scale_num + 128) >> 8);
        a8->font.base_line = (font->base_line * scale_num) / 256;
    }
    a8->source = font;
    a8->glyphs = glyphs;
    a8->scale_num = scale_num;
    a8->base_px = base_px;
    a8->target_px = target_px;
    a8->decoded = decoded;
    if (s_cache_n < SCALED_CACHE_MAX) {
        s_cache[s_cache_n++] = a8;
    }
    return &a8->font;
}

const lv_font_t *a8_font(const lv_font_t *font)
{
    return a8_font_scaled(font, 60, 60);
}
