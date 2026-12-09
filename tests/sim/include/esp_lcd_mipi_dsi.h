#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_lcd_types.h"
#include "esp_lcd_panel_io.h"
typedef struct sim_dsi_bus *esp_lcd_dsi_bus_handle_t;
typedef int mipi_dsi_phy_clock_source_t;
typedef int mipi_dsi_dpi_clock_source_t;
#define MIPI_DSI_DPI_CLK_SRC_DEFAULT 0
typedef struct { int bus_id; uint8_t num_data_lanes; mipi_dsi_phy_clock_source_t phy_clk_src; uint32_t lane_bit_rate_mbps; } esp_lcd_dsi_bus_config_t;
typedef struct { uint8_t virtual_channel; int lcd_cmd_bits; int lcd_param_bits; } esp_lcd_dbi_io_config_t;
typedef struct {
    uint32_t h_size, v_size, hsync_pulse_width, hsync_back_porch, hsync_front_porch;
    uint32_t vsync_pulse_width, vsync_back_porch, vsync_front_porch;
} esp_lcd_video_timing_t;
typedef struct {
    uint8_t virtual_channel;
    mipi_dsi_dpi_clock_source_t dpi_clk_src;
    uint32_t dpi_clock_freq_mhz;
    lcd_color_format_t pixel_format;
    lcd_color_format_t in_color_format, out_color_format;
    uint8_t num_fbs;
    esp_lcd_video_timing_t video_timing;
    struct { uint32_t use_dma2d: 1; uint32_t disable_lp: 1; } flags;
} esp_lcd_dpi_panel_config_t;
typedef struct { int unused; } esp_lcd_dpi_panel_event_data_t;
typedef bool (*esp_lcd_dpi_panel_general_cb_t)(esp_lcd_panel_handle_t panel, esp_lcd_dpi_panel_event_data_t *edata,
                                               void *user_ctx);
typedef esp_lcd_dpi_panel_general_cb_t esp_lcd_dpi_panel_color_trans_done_cb_t;
typedef esp_lcd_dpi_panel_general_cb_t esp_lcd_dpi_panel_frame_buf_complete_cb_t;
typedef struct {
    esp_lcd_dpi_panel_color_trans_done_cb_t on_color_trans_done;
    esp_lcd_dpi_panel_general_cb_t on_vsync;
    esp_lcd_dpi_panel_frame_buf_complete_cb_t on_frame_buf_complete;
} esp_lcd_dpi_panel_event_callbacks_t;
#ifdef __cplusplus
extern "C" {
#endif
esp_err_t esp_lcd_dpi_panel_get_frame_buffer(esp_lcd_panel_handle_t dpi_panel, uint32_t fb_num, void **fb0, ...);
esp_err_t esp_lcd_dpi_panel_register_event_callbacks(esp_lcd_panel_handle_t panel,
                                                     const esp_lcd_dpi_panel_event_callbacks_t *cbs, void *user_ctx);
esp_err_t esp_lcd_new_dsi_bus(const esp_lcd_dsi_bus_config_t *config, esp_lcd_dsi_bus_handle_t *ret);
esp_err_t esp_lcd_del_dsi_bus(esp_lcd_dsi_bus_handle_t bus);
esp_err_t esp_lcd_new_panel_io_dbi(esp_lcd_dsi_bus_handle_t bus, const esp_lcd_dbi_io_config_t *config,
                                   esp_lcd_panel_io_handle_t *ret_io);
#ifdef __cplusplus
}
#endif
