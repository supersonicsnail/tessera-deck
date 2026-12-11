/* A 4-bit font handed out as 8-bit glyphs, decoded once (a8_font.c). */
#pragma once
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/* A font that draws exactly like `font` (a plain 4 bpp lv_font_fmt_txt font) but whose glyphs are 8 bpp: each one is
 * decoded on first use and kept, so LVGL draws it from the kept bitmap instead of decoding it on every draw. Returns
 * `font` itself if it is not such a font or memory runs out. */
const lv_font_t *a8_font(const lv_font_t *font);

#ifdef __cplusplus
}
#endif
