#include "nvs_keep.h"

#include "nvs.h"

void nvs_keep_u8(const char *name_space, const char *key, uint8_t value)
{
    nvs_handle_t handle;
    uint8_t stored = 0;
    if (nvs_open(name_space, NVS_READWRITE, &handle) != ESP_OK) return;
    if ((nvs_get_u8(handle, key, &stored) != ESP_OK || stored != value) && nvs_set_u8(handle, key, value) == ESP_OK)
        nvs_commit(handle);
    nvs_close(handle);
}

void nvs_keep_i16(const char *name_space, const char *key, int16_t value)
{
    nvs_handle_t handle;
    int16_t stored = 0;
    if (nvs_open(name_space, NVS_READWRITE, &handle) != ESP_OK) return;
    if ((nvs_get_i16(handle, key, &stored) != ESP_OK || stored != value) && nvs_set_i16(handle, key, value) == ESP_OK)
        nvs_commit(handle);
    nvs_close(handle);
}
