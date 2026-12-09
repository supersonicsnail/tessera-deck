#pragma once
#include <stdbool.h>
#include "esp_lcd_types.h"
#ifdef __cplusplus
extern "C" {
#endif
esp_err_t esp_lcd_panel_reset(esp_lcd_panel_handle_t panel);
esp_err_t esp_lcd_panel_init(esp_lcd_panel_handle_t panel);
esp_err_t esp_lcd_panel_disp_on_off(esp_lcd_panel_handle_t panel, bool on);
esp_err_t esp_lcd_panel_disp_sleep(esp_lcd_panel_handle_t panel, bool sleep);
esp_err_t esp_lcd_panel_del(esp_lcd_panel_handle_t panel);
#ifdef __cplusplus
}
#endif
