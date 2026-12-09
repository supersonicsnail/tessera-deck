/* LVGL's configuration for the frame bench: the firmware's Kconfig values (esp/build/idf6/config/sdkconfig.h), with
 * no RTOS: the bench draws in its one thread, as each of the panel's draw threads does. */
#pragma once
#include PERF_SDKCONFIG
#undef CONFIG_LV_OS_FREERTOS
#undef CONFIG_LV_OS_USE_FREERTOS
#undef CONFIG_LV_USE_FREERTOS_TASK_NOTIFY
#undef CONFIG_LV_USE_OS
#define CONFIG_LV_OS_NONE 1
#define CONFIG_LV_USE_OS 0
#undef CONFIG_LV_USE_PPA
#undef CONFIG_LV_USE_DRAW_PPA
#undef CONFIG_LV_DRAW_SW_ASM_CUSTOM
#undef CONFIG_LV_USE_DRAW_SW_ASM
#define CONFIG_LV_USE_DRAW_SW_ASM 0
#undef CONFIG_LV_DRAW_SW_ASM_NONE
#define CONFIG_LV_DRAW_SW_ASM_NONE 1
/* One draw unit without an RTOS: the bench measures the work of drawing, which the panel splits over two threads. */
#undef CONFIG_LV_DRAW_SW_DRAW_UNIT_CNT
#define CONFIG_LV_DRAW_SW_DRAW_UNIT_CNT 1
