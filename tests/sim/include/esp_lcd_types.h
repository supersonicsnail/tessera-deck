#pragma once
#include <stdint.h>
#include "esp_err.h"
typedef struct sim_lcd_io *esp_lcd_panel_io_handle_t;
typedef struct sim_lcd_panel *esp_lcd_panel_handle_t;
typedef enum { LCD_RGB_ELEMENT_ORDER_RGB = 0, LCD_RGB_ELEMENT_ORDER_BGR = 1 } lcd_rgb_element_order_t;
typedef enum { LCD_COLOR_FMT_RGB565 = 1, LCD_COLOR_FMT_RGB666 = 2, LCD_COLOR_FMT_RGB888 = 3 } lcd_color_format_t;
typedef struct {
    int reset_gpio_num;
    lcd_rgb_element_order_t rgb_ele_order;
    int data_endian;
    uint32_t bits_per_pixel;
    struct { uint32_t reset_active_high: 1; } flags;
    void *vendor_config;
} esp_lcd_panel_dev_config_t;
