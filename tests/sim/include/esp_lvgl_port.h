/* esp_lvgl_port's API, run on a PC: one LVGL task (a thread) under a recursive lock, a display whose areas are turned
 * into a portrait frame buffer like the PPA does (sw_rotate), and the GT9271 model as the touch input. The frame
 * buffer is what the screenshot command reads, in the panel's own 800 x 1280 orientation. */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "lvgl.h"
#include "esp_lcd_types.h"
#include "esp_lcd_touch.h"
typedef struct {
    int task_priority;
    int task_stack;
    int task_affinity;
    uint32_t task_stack_caps;
    int task_max_sleep_ms;
    int timer_period_ms;
} lvgl_port_cfg_t;
#define ESP_LVGL_PORT_INIT_CONFIG() \
    { .task_priority = 4, .task_stack = 7168, .task_affinity = -1, .task_stack_caps = 0, .task_max_sleep_ms = 500, .timer_period_ms = 5 }
typedef struct {
    esp_lcd_panel_io_handle_t io_handle;
    esp_lcd_panel_handle_t panel_handle;
    esp_lcd_panel_handle_t control_handle;
    uint32_t buffer_size;
    bool double_buffer;
    uint32_t trans_size;
    uint32_t hres, vres;
    bool monochrome;
    struct { bool swap_xy, mirror_x, mirror_y; } rotation;
    lv_color_format_t color_format;
    struct {
        unsigned int buff_dma: 1;
        unsigned int buff_spiram: 1;
        unsigned int sw_rotate: 1;
        unsigned int swap_bytes: 1;
        unsigned int full_refresh: 1;
        unsigned int direct_mode: 1;
    } flags;
} lvgl_port_display_cfg_t;
typedef struct { struct { unsigned int avoid_tearing: 1; } flags; } lvgl_port_display_dsi_cfg_t;
typedef struct { lv_display_t *disp; esp_lcd_touch_handle_t handle; struct { float x, y; } scale; } lvgl_port_touch_cfg_t;
typedef enum { LVGL_PORT_EVENT_DISPLAY = 0x01, LVGL_PORT_EVENT_TOUCH = 0x02, LVGL_PORT_EVENT_ENCODER = 0x04, LVGL_PORT_EVENT_USER = 0x80 } lvgl_port_event_type_t;
#ifdef __cplusplus
extern "C" {
#endif
esp_err_t lvgl_port_init(const lvgl_port_cfg_t *cfg);
lv_display_t *lvgl_port_add_disp_dsi(const lvgl_port_display_cfg_t *disp_cfg, const lvgl_port_display_dsi_cfg_t *dsi_cfg);
lv_indev_t *lvgl_port_add_touch(const lvgl_port_touch_cfg_t *touch_cfg);
bool lvgl_port_lock(uint32_t timeout_ms);
void lvgl_port_unlock(void);
/* The LVGL task here looks every millisecond anyway: nothing to wake. */
static inline esp_err_t lvgl_port_task_wake(lvgl_port_event_type_t event, void *param) { (void)event; (void)param; return ESP_OK; }
#ifdef __cplusplus
}
#endif
