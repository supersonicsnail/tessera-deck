/* Fixed, opaque rows on the turned display. The UI owns the layout until the refresh ends. */
#pragma once
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const uint8_t *mask;
    int16_t x, y;
    uint16_t w, h, stride;
} bsp_run_glyph_t;

typedef struct {
    lv_area_t box;
    lv_color_t color;
    int count;
    bsp_run_glyph_t glyphs[80];
} bsp_label_run_t;

typedef struct {
    lv_area_t card, dot;
    lv_color_t card_color, dot_color;
    int radius, dot_radius;  /* dot_radius 0: no dot */
    bsp_label_run_t labels[6];
} bsp_text_row_t;

void bsp_prepare_label_run(bsp_label_run_t *run, const lv_draw_label_dsc_t *label, int32_t w, int32_t h);
bool bsp_draw_text_row(lv_layer_t *layer, bsp_text_row_t *row, lv_color_t background);

#ifdef __cplusplus
}
#endif
