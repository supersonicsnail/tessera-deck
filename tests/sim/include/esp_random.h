#pragma once
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
uint32_t esp_random(void);  /* seeded by SIM_SEED, so a run can be repeated */
#ifdef __cplusplus
}
#endif
