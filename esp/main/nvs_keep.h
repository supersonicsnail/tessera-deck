#pragma once
/* Small settings kept in NVS. A value that is already stored is not written again: the host repeats its settings on
 * every connect, and the NVS partition is small. */
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void nvs_keep_u8(const char *name_space, const char *key, uint8_t value);
void nvs_keep_i16(const char *name_space, const char *key, int16_t value);

#ifdef __cplusplus
}
#endif
