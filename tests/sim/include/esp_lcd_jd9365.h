/* The timing below is copied from waveshare/esp_lcd_jd9365 2.0.0 (esp_lcd_jd9365.h), the driver the firmware uses;
 * tests/test_virtual_panel.py checks that it still matches the managed component. */
#pragma once
#include "esp_lcd_mipi_dsi.h"
typedef struct { int cmd; const void *data; size_t data_bytes; unsigned int delay_ms; } jd9365_lcd_init_cmd_t;
typedef struct {
    const jd9365_lcd_init_cmd_t *init_cmds;
    uint16_t init_cmds_size;
    struct { esp_lcd_dsi_bus_handle_t dsi_bus; const esp_lcd_dpi_panel_config_t *dpi_config; uint8_t lane_num; } mipi_config;
} jd9365_vendor_config_t;
#define JD9365_800_1280_PANEL_60HZ_DPI_CONFIG(px_format) \
    {                                                    \
        .virtual_channel = 0,                            \
        .dpi_clk_src = MIPI_DSI_DPI_CLK_SRC_DEFAULT,     \
        .dpi_clock_freq_mhz = 80,                        \
        .pixel_format = px_format,                       \
        .num_fbs = 1,                                    \
        .video_timing = {                                \
            .h_size = 800,                               \
            .v_size = 1280,                              \
            .hsync_pulse_width = 20,                     \
            .hsync_back_porch = 20,                      \
            .hsync_front_porch = 40,                     \
            .vsync_pulse_width = 4,                      \
            .vsync_back_porch = 10,                      \
            .vsync_front_porch = 30,                     \
        },                                               \
        .flags = {.use_dma2d = 1},                       \
    }
#ifdef __cplusplus
extern "C" {
#endif
esp_err_t esp_lcd_new_panel_jd9365(esp_lcd_panel_io_handle_t io, const esp_lcd_panel_dev_config_t *config,
                                   esp_lcd_panel_handle_t *ret_panel);
#ifdef __cplusplus
}
#endif
