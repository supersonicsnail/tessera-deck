/* FreeRTOS on pthreads: tasks are threads with the stack size the firmware asks for (times SIM_STACK_FACTOR, since
 * a 64-bit PC needs more stack than the 32-bit P4), painted so the `state` answer shows how much each task used. */
#pragma once
#include <stdint.h>
#include <stddef.h>
typedef int BaseType_t;
typedef unsigned int UBaseType_t;
typedef uint32_t TickType_t;
typedef void *TaskHandle_t;
typedef void (*TaskFunction_t)(void *);
#define pdTRUE 1
#define pdFALSE 0
#define pdPASS 1
#define pdFAIL 0
#define portMAX_DELAY ((TickType_t)0xffffffffUL)
#define portTICK_PERIOD_MS (1000 / CONFIG_FREERTOS_HZ)
#define pdMS_TO_TICKS(ms) ((TickType_t)(((uint64_t)(ms) * CONFIG_FREERTOS_HZ) / 1000))
#define tskNO_AFFINITY 0x7fffffff
#include "sdkconfig.h"
