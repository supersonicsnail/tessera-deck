/*
 * A timeline of LVGL's work for the speed work (FQ_TL): LVGL's profiler hooks record each begin and end, with the
 * time, the core and the task, into a PSRAM ring (prof_sampler.c). Off in normal builds; a local test build turns it
 * on with CONFIG_LV_USE_PROFILER=y, CONFIG_LV_PROFILER_INCLUDE="<absolute path of this file>" and the
 * CONFIG_LV_PROFILER_REFR / _DRAW groups (see .local/hw/timeline.py).
 */
#ifndef BSP_LV_TIMELINE_H
#define BSP_LV_TIMELINE_H

#ifdef __cplusplus
extern "C" {
#endif

void bsp_tl_rec(const char *tag, int phase);

#ifdef __cplusplus
}
#endif

#define LV_PROFILER_BEGIN bsp_tl_rec(__func__, 1)
#define LV_PROFILER_END bsp_tl_rec(__func__, 0)
#define LV_PROFILER_BEGIN_TAG(tag) bsp_tl_rec((tag), 1)
#define LV_PROFILER_END_TAG(tag) bsp_tl_rec((tag), 0)

#endif
