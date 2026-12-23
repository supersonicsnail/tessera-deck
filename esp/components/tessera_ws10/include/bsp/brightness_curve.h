/* Gamma 2.2 brightness curve and smooth fade interpolation. Pure C (no ESP-IDF dependency), shared with native tests. */
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Maps 0..100% slider value to 0..255 I2C backlight register (0x96) via gamma 2.2:
 * 0% -> 0 (off), 1% -> 1 (dimmest visible level), 100% -> 255 (full). */
static inline uint8_t bsp_brightness_gamma(int brightness_percent)
{
    static const uint8_t lut[101] = {
          0,   1,   1,   1,   1,   1,   1,   1,   1,   1,
          2,   2,   2,   3,   3,   4,   5,   5,   6,   7,
          7,   8,   9,  10,  11,  12,  13,  14,  15,  17,
         18,  19,  21,  22,  24,  25,  27,  29,  30,  32,
         34,  36,  38,  40,  42,  44,  46,  48,  51,  53,
         55,  58,  60,  63,  66,  68,  71,  74,  77,  80,
         83,  86,  89,  92,  96,  99, 102, 106, 109, 113,
        116, 120, 124, 128, 131, 135, 139, 143, 148, 152,
        156, 160, 165, 169, 174, 178, 183, 188, 192, 197,
        202, 207, 212, 217, 223, 228, 233, 238, 244, 249,
        255
    };
    if (brightness_percent <= 0) {
        return 0;
    }
    if (brightness_percent >= 100) {
        return 255;
    }
    return lut[brightness_percent];
}

/* Linear interpolation between start_raw and target_raw over duration_ms at elapsed_ms.
 * Returns target_raw immediately when duration_ms == 0 or elapsed_ms >= duration_ms. */
static inline uint8_t bsp_brightness_fade_step(uint8_t start_raw, uint8_t target_raw,
                                               uint32_t elapsed_ms, uint32_t duration_ms)
{
    if (duration_ms == 0 || elapsed_ms >= duration_ms || start_raw == target_raw) {
        return target_raw;
    }
    const int32_t delta = (int32_t)target_raw - (int32_t)start_raw;
    const int32_t num = delta * (int32_t)elapsed_ms;
    const int32_t half = (int32_t)(duration_ms / 2U);
    const int32_t rounded = num >= 0 ? (num + half) / (int32_t)duration_ms
                                     : (num - half) / (int32_t)duration_ms;
    const int32_t value = (int32_t)start_raw + rounded;
    return value < 0 ? 0 : (value > 255 ? 255 : (uint8_t)value);
}

#ifdef __cplusplus
}
#endif
