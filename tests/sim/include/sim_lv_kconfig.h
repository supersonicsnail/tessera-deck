/* LVGL's configuration for the virtual panel: the firmware's Kconfig values (lv_conf_kconfig.h reads this through
 * LV_CONF_KCONFIG_EXTERNAL_INCLUDE), with the RTOS layer swapped for pthreads. Everything else, from fonts and draw
 * units to buffer alignment and image cache sizes, is what the board runs. */
#pragma once
#include "sdkconfig.h"
#undef CONFIG_LV_OS_FREERTOS
#undef CONFIG_LV_OS_USE_FREERTOS
#undef CONFIG_LV_USE_FREERTOS_TASK_NOTIFY
#undef CONFIG_LV_USE_OS
#define CONFIG_LV_OS_PTHREAD 1
#define CONFIG_LV_USE_OS 1 /* LV_OS_PTHREAD */
/* No ESP32 assembly or PPA draw unit on a PC. */
#undef CONFIG_LV_USE_PPA
#undef CONFIG_LV_USE_DRAW_PPA
#undef CONFIG_LV_DRAW_SW_ASM_CUSTOM
#undef CONFIG_LV_USE_DRAW_SW_ASM
#define CONFIG_LV_USE_DRAW_SW_ASM 0
#undef CONFIG_LV_DRAW_SW_ASM_NONE
#define CONFIG_LV_DRAW_SW_ASM_NONE 1
