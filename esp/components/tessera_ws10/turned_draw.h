/* Drawing straight into the panel's own orientation (turned_draw.c). Private to this component. */
#pragma once
#include <stdbool.h>
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Takes over LVGL's RGB565 blending. Call after lv_display_set_buffers() and lv_display_set_rotation(). From then on the
 * display's draw buffers hold each stripe already turned to the panel (a quarter turn needs rotation 90 or 270; other
 * rotations keep the upright stripes): w x h landscape pixels become an h-wide, w-tall picture that goes into the
 * frame buffer as a flat copy. Every other layer is drawn exactly as LVGL would. */
void turned_draw_start(lv_display_t *display);

/* Whether stripes are turned while drawing. Switch only between frames, with the display locked, then redraw the whole
 * screen: the flush has to read the stripes the same way they were drawn. */
bool turned_draw_on(void);
void turned_draw_set(bool on);
/* Updates the quarter-turn direction after lv_display_set_rotation() and forgets any cached turned pictures. */
void turned_draw_set_rotation(lv_display_rotation_t rotation);

/* A picture kept turned: an RGB565 picture (an LVGL snapshot) rearranged in place into the order the turned stripes
 * hold it, one landscape column after another, so drawing it opaque is a memcpy per column. LVGL still sees the w x h
 * picture it was; only this blend handler reads its pixels. False (the picture unchanged) without a quarter turn or
 * memory for the rearranging. Forget it before it is freed. */
bool turned_picture_make(void *data, int32_t w, int32_t h, int32_t stride);
/* The same picture made without a second full-size buffer: begin() keeps `data` (w x h, not drawn yet) as a turned
 * picture, then put() writes rows y0..y0+rows-1 of it from an upright RGB565 band. False without a quarter turn or a
 * free place: then draw it upright (turned_picture_make). */
bool turned_picture_begin(void *data, int32_t w, int32_t h, int32_t stride);
void turned_picture_put(void *data, const void *band, int32_t band_stride, int32_t y0, int32_t rows);
void turned_picture_forget(const void *data);
/* Whether `data` is a picture turned or begun here (and not forgotten since). */
bool turned_picture_known(const void *data);

#ifdef __cplusplus
}
#endif
