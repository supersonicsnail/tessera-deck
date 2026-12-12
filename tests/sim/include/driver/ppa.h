/* The P4's PPA (pixel-processing accelerator), scale-rotate-mirror part only, as frame_pipe.c uses it. The model in
 * sim_hw.cpp turns and copies RGB565 blocks with LVGL's software rotation and checks the arguments as ESP-IDF does. */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
typedef struct sim_ppa_client *ppa_client_handle_t;
typedef enum { PPA_OPERATION_SRM = 0, PPA_OPERATION_BLEND, PPA_OPERATION_FILL } ppa_operation_t;
typedef enum {
    PPA_DATA_BURST_LENGTH_8 = 8, PPA_DATA_BURST_LENGTH_16 = 16, PPA_DATA_BURST_LENGTH_32 = 32,
    PPA_DATA_BURST_LENGTH_64 = 64, PPA_DATA_BURST_LENGTH_128 = 128
} ppa_data_burst_length_t;
typedef struct {
    ppa_operation_t oper_type;
    uint32_t max_pending_trans_num;
    ppa_data_burst_length_t data_burst_length;
    struct { uint32_t allow_pd: 1; } flags;
} ppa_client_config_t;
typedef struct { int unused; } ppa_event_data_t;
typedef bool (*ppa_event_callback_t)(ppa_client_handle_t ppa_client, ppa_event_data_t *event_data, void *user_data);
typedef struct { ppa_event_callback_t on_trans_done; } ppa_event_callbacks_t;
typedef enum { PPA_SRM_COLOR_MODE_ARGB8888 = 0, PPA_SRM_COLOR_MODE_RGB888, PPA_SRM_COLOR_MODE_RGB565 } ppa_srm_color_mode_t;
typedef enum {
    PPA_SRM_ROTATION_ANGLE_0 = 0, PPA_SRM_ROTATION_ANGLE_90, PPA_SRM_ROTATION_ANGLE_180, PPA_SRM_ROTATION_ANGLE_270
} ppa_srm_rotation_angle_t;
typedef enum { PPA_TRANS_MODE_BLOCKING = 0, PPA_TRANS_MODE_NON_BLOCKING } ppa_trans_mode_t;
typedef struct {
    const void *buffer;
    uint32_t pic_w, pic_h, block_w, block_h, block_offset_x, block_offset_y;
    ppa_srm_color_mode_t srm_cm;
} ppa_in_pic_blk_config_t;
typedef struct {
    void *buffer;
    uint32_t buffer_size, pic_w, pic_h, block_offset_x, block_offset_y;
    ppa_srm_color_mode_t srm_cm;
} ppa_out_pic_blk_config_t;
typedef struct {
    ppa_in_pic_blk_config_t in;
    ppa_out_pic_blk_config_t out;
    ppa_srm_rotation_angle_t rotation_angle;
    float scale_x, scale_y;
    bool mirror_x, mirror_y, rgb_swap, byte_swap;
    int alpha_update_mode;
    uint32_t alpha_fix_val;
    ppa_trans_mode_t mode;
    void *user_data;
} ppa_srm_oper_config_t;
#ifdef __cplusplus
extern "C" {
#endif
esp_err_t ppa_register_client(const ppa_client_config_t *config, ppa_client_handle_t *ret_client);
esp_err_t ppa_unregister_client(ppa_client_handle_t ppa_client);
esp_err_t ppa_client_register_event_callbacks(ppa_client_handle_t ppa_client, const ppa_event_callbacks_t *cbs);
esp_err_t ppa_do_scale_rotate_mirror(ppa_client_handle_t ppa_client, const ppa_srm_oper_config_t *config);
#ifdef __cplusplus
}
#endif
