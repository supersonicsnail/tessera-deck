/*
 * A sampling profiler for the speed work (FQ_PROF): a timer interrupt on each core records the program counter it
 * interrupted, into a PSRAM array. The host turns the addresses into function names (addr2line on the ELF). Board only.
 */
#include "bsp/esp-bsp.h"

#include <string.h>
#include "driver/gptimer.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "riscv/csr.h"

#define PROF_MAX 32768  /* samples per core */

static uint32_t *s_pc[2];
static volatile uint32_t s_n[2];
static gptimer_handle_t s_timer[2];
static volatile bool s_on;

static IRAM_ATTR bool on_tick(gptimer_handle_t timer, const gptimer_alarm_event_data_t *event, void *user)
{
    (void)timer;
    (void)event;
    const int core = (int)(intptr_t)user;
    if (s_on && s_n[core] < PROF_MAX) {
        s_pc[core][s_n[core]] = (uint32_t)RV_READ_CSR(mepc);
        s_n[core] = s_n[core] + 1;
    }
    return false;
}

static void start_timer(void *arg)
{
    const int core = (int)(intptr_t)arg;
    const gptimer_config_t config = {
        .clk_src = GPTIMER_CLK_SRC_DEFAULT,
        .direction = GPTIMER_COUNT_UP,
        .resolution_hz = 1000000,
        .intr_priority = 3,
    };
    if (gptimer_new_timer(&config, &s_timer[core]) == ESP_OK) {
        const gptimer_event_callbacks_t callbacks = {.on_alarm = on_tick};
        gptimer_register_event_callbacks(s_timer[core], &callbacks, (void *)(intptr_t)core);
        /* 9973 Hz, a prime-ish period so the samples do not lock onto a loop of the drawing. */
        const gptimer_alarm_config_t alarm = {.alarm_count = 211, .reload_count = 0, .flags.auto_reload_on_alarm = true};
        gptimer_set_alarm_action(s_timer[core], &alarm);
        gptimer_enable(s_timer[core]);  /* the interrupt is allocated on this core */
        gptimer_start(s_timer[core]);
    }
    vTaskDelete(NULL);
}

bool bsp_prof_start(void)
{
    if (!s_pc[0]) {
        s_pc[0] = heap_caps_malloc(PROF_MAX * sizeof(uint32_t), MALLOC_CAP_SPIRAM);
        s_pc[1] = heap_caps_malloc(PROF_MAX * sizeof(uint32_t), MALLOC_CAP_SPIRAM);
        if (!s_pc[0] || !s_pc[1]) {
            return false;
        }
        for (int core = 0; core < 2; ++core) {
            xTaskCreatePinnedToCore(start_timer, "prof", 3072, (void *)(intptr_t)core, 20, NULL, core);
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    s_n[0] = s_n[1] = 0;
    s_on = true;
    return true;
}

void bsp_prof_stop(void)
{
    s_on = false;
}

int bsp_prof_samples(int core, const uint32_t **pcs)
{
    if (core < 0 || core > 1 || !s_pc[core]) {
        *pcs = NULL;
        return 0;
    }
    *pcs = s_pc[core];
    return (int)s_n[core];
}
