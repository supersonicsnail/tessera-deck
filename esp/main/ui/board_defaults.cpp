#include "screens.h"

/* Weak: the board's own replace them. */
#define DEFAULT extern "C" __attribute__((weak))
DEFAULT bool bsp_display_picture_turn(lv_draw_buf_t *) { return false; }
DEFAULT bool bsp_display_picture_begin(lv_draw_buf_t *) { return false; }
DEFAULT void bsp_display_picture_put(lv_draw_buf_t *, const lv_draw_buf_t *, int32_t) {}
DEFAULT void bsp_display_picture_forget(const lv_draw_buf_t *) {}
DEFAULT bool bsp_display_glide(lv_obj_t *, const lv_area_t *, lv_color_t, lv_draw_buf_t *const *, const int32_t *) {
    return false;
}
DEFAULT bool bsp_display_show_picture(lv_obj_t *, const lv_area_t *, lv_color_t, lv_draw_buf_t *, int32_t) {
    return false;
}
DEFAULT void bsp_display_cull_children(lv_obj_t *) {}
DEFAULT void bsp_display_set_tile_cuts(const int16_t *, int, const int16_t *, int) {}
DEFAULT uint32_t bsp_display_scan_age_us(void) { return 0; }
/* The native UI tests have no Wi-Fi: an empty line hides it in the About sheet. */
DEFAULT int link_wifi_line(char *out, size_t size) {
    if (size) out[0] = '\0';
    return -1;
}
