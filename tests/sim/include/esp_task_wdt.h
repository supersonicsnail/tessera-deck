#pragma once
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#ifdef __cplusplus
extern "C" {
#endif
esp_err_t esp_task_wdt_add(TaskHandle_t task);  /* the watchdog really fires: CONFIG_ESP_TASK_WDT_TIMEOUT_S */
esp_err_t esp_task_wdt_reset(void);
#ifdef __cplusplus
}
#endif
