#pragma once
#include "esp_lcd_touch.h"
#define ESP_LCD_TOUCH_IO_I2C_GT911_ADDRESS (0x5D)
#define ESP_LCD_TOUCH_IO_I2C_GT911_ADDRESS_BACKUP (0x14)
#define ESP_LCD_TOUCH_IO_I2C_GT911_CONFIG()           \
    {                                                 \
        .dev_addr = ESP_LCD_TOUCH_IO_I2C_GT911_ADDRESS, \
        .control_phase_bytes = 1,                     \
        .dc_bit_offset = 0,                           \
        .lcd_cmd_bits = 16,                           \
        .flags = {.disable_control_phase = 1},        \
    }
#ifdef __cplusplus
extern "C" {
#endif
esp_err_t esp_lcd_touch_new_i2c_gt911(esp_lcd_panel_io_handle_t io, const esp_lcd_touch_config_t *config,
                                      esp_lcd_touch_handle_t *out_touch);
#ifdef __cplusplus
}
#endif
