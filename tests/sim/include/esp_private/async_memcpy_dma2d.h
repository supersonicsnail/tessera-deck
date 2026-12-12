/* The P4's DMA2D 2D window copy (esp_private/async_memcpy_dma2d.h in ESP-IDF), as frame_pipe.c uses it for a swipe's
 * frames. The model in sim_hw.cpp copies at once and calls back, and checks the windows as ESP-IDF does. */
#pragma once
#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef uint32_t esp_color_fourcc_t;
#define ESP_COLOR_FOURCC_RGB16 0x50424752u  /* 'RGBP' */
typedef struct async_memcpy_dma2d_t *async_memcpy_dma2d_handle_t;
typedef struct { int unused; } async_memcpy_dma2d_event_data_t;
typedef bool (*async_memcpy_dma2d_isr_cb_t)(async_memcpy_dma2d_handle_t mcp, async_memcpy_dma2d_event_data_t *edata,
                                            void *cb_args);
typedef struct {
    uint32_t backlog;
    size_t dma_burst_size;
    uint32_t intr_priority;
} async_memcpy_dma2d_config_t;
typedef struct {
    const void *src_buffer;
    uint32_t src_stride, src_height, src_x, src_y;
    void *dst_buffer;
    uint32_t dst_stride, dst_height, dst_x, dst_y;
    uint32_t copy_width, copy_height;
    esp_color_fourcc_t pixel_format;
} async_memcpy_dma2d_trans_desc_t;
esp_err_t esp_async_memcpy_install_dma2d(const async_memcpy_dma2d_config_t *config, async_memcpy_dma2d_handle_t *ret_hdl);
esp_err_t esp_async_memcpy_uninstall_dma2d(async_memcpy_dma2d_handle_t mcp);
esp_err_t esp_async_memcpy_dma2d(async_memcpy_dma2d_handle_t mcp, const async_memcpy_dma2d_trans_desc_t *trans,
                                 async_memcpy_dma2d_isr_cb_t cb_isr, void *cb_args);
#ifdef __cplusplus
}
#endif
