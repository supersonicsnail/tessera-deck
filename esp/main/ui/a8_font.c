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
    _Atomic(uint8_t *) *decoded;
} a8_t;

static uint8_t *decode(const lv_font_fmt_txt_dsc_t *fdsc, uint32_t gid)
{
    const lv_font_fmt_txt_glyph_dsc_t *g = &fdsc->glyph_dsc[gid];
    const int32_t w = g->box_w, h = g->box_h;
    uint8_t *out = heap_caps_malloc((size_t)w * (size_t)h, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!out) {
        out = malloc((size_t)w * (size_t)h);
    }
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
    return out;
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
    uint8_t *made = decode((const lv_font_fmt_txt_dsc_t *)a8->source->dsc, gid);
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
    if (!lv_font_get_glyph_dsc_fmt_txt(font, out, letter, next)) {
        return false;
    }
    out->format = LV_FONT_GLYPH_FORMAT_A8;
    out->stride = 0;  /* the kept glyph is packed, box_w bytes a line */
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

const lv_font_t *a8_font(const lv_font_t *font)
{
    if (!font || font->get_glyph_dsc != lv_font_get_glyph_dsc_fmt_txt || font->get_glyph_bitmap != lv_font_get_bitmap_fmt_txt) {
        return font;
    }
    const lv_font_fmt_txt_dsc_t *fdsc = (const lv_font_fmt_txt_dsc_t *)font->dsc;
    if (fdsc->bpp != 4 || fdsc->bitmap_format != LV_FONT_FMT_TXT_PLAIN || fdsc->stride != 0) {
        return font;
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
    a8->font = *font;
    a8->font.get_glyph_dsc = get_dsc;
    a8->font.get_glyph_bitmap = get_bitmap;
    a8->font.static_bitmap = 1;
    a8->source = font;
    a8->glyphs = glyphs;
    a8->decoded = decoded;
    return &a8->font;
}
