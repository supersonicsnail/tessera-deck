#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "driver/gpio.h"
#include "esp_lcd_panel_io.h"
typedef struct sim_touch *esp_lcd_touch_handle_t;
typedef struct {
    uint16_t x_max, y_max;
    gpio_num_t rst_gpio_num, int_gpio_num;
    struct { unsigned int reset: 1; unsigned int interrupt: 1; } levels;
    struct { unsigned int swap_xy: 1; unsigned int mirror_x: 1; unsigned int mirror_y: 1; } flags;
    void (*process_coordinates)(esp_lcd_touch_handle_t tp, uint16_t *x, uint16_t *y, uint16_t *strength,
                                uint8_t *point_num, uint8_t max_point_num);  /* sees every point of each read */
    void *interrupt_callback, *user_data, *driver_data;
} esp_lcd_touch_config_t;
#ifdef __cplusplus
extern "C"
#endif
esp_err_t esp_lcd_touch_del(esp_lcd_touch_handle_t tp);
