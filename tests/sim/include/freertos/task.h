#pragma once
#include "FreeRTOS.h"
#ifdef __cplusplus
extern "C" {
#endif
BaseType_t xTaskCreatePinnedToCore(TaskFunction_t fn, const char *name, uint32_t stack_bytes, void *arg,
                                   UBaseType_t priority, TaskHandle_t *out, BaseType_t core);
static inline BaseType_t xTaskCreate(TaskFunction_t fn, const char *name, uint32_t stack_bytes, void *arg,
                                     UBaseType_t priority, TaskHandle_t *out)
{
    return xTaskCreatePinnedToCore(fn, name, stack_bytes, arg, priority, out, tskNO_AFFINITY);
}
void vTaskDelay(TickType_t ticks);
void vTaskDelete(TaskHandle_t task);  /* only nullptr (the calling task) is supported */
TickType_t xTaskGetTickCount(void);
#ifdef __cplusplus
}
#endif
