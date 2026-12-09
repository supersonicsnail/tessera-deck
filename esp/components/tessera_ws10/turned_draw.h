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

#ifdef __cplusplus
}
#endif
