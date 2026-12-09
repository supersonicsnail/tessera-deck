#pragma once
#include "esp_err.h"
typedef struct sim_ldo *esp_ldo_channel_handle_t;
typedef struct { int chan_id; int voltage_mv; struct { uint32_t adjustable: 1; uint32_t owned_by_hw: 1; } flags; } esp_ldo_channel_config_t;
#ifdef __cplusplus
extern "C" {
#endif
esp_err_t esp_ldo_acquire_channel(const esp_ldo_channel_config_t *config, esp_ldo_channel_handle_t *out);
esp_err_t esp_ldo_release_channel(esp_ldo_channel_handle_t chan);
#ifdef __cplusplus
}
#endif
