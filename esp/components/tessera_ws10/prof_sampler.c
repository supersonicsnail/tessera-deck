/*
 * A sampling profiler for the speed work (FQ_PROF): a timer interrupt on each core records the program counter it
 * interrupted and that code's return address (its caller), two words a sample, into a PSRAM array. The host turns the
 * addresses into function names (addr2line on the ELF). Board only.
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
#include "esp_timer.h"
#include "esp_cpu.h"

#define PROF_MAX 65536  /* words per core: two a sample */

/* The FreeRTOS port keeps, on entry to a first-level interrupt, the interrupted task's stack pointer in its TCB's first
 * word; the saved frame there starts mepc, ra (riscv/rvruntime-frames.h). */
extern void *volatile pxCurrentTCBs[];
extern volatile uint32_t port_uxInterruptNesting[];

static uint32_t *s_pc[2];
static volatile uint32_t s_n[2];
static gptimer_handle_t s_timer[2];
static volatile bool s_on;

static IRAM_ATTR bool on_tick(gptimer_handle_t timer, const gptimer_alarm_event_data_t *event, void *user)
{
    (void)timer;
    (void)event;
    const int core = (int)(intptr_t)user;
    if (s_on && s_n[core] + 2 <= PROF_MAX) {
        uint32_t ra = 0;
        void *tcb = pxCurrentTCBs[core];
        if (port_uxInterruptNesting[core] == 1 && tcb) {
            const uint32_t *frame = *(uint32_t *const *)tcb;
            ra = frame[1];
        }
        s_pc[core][s_n[core]] = (uint32_t)RV_READ_CSR(mepc);
        s_pc[core][s_n[core] + 1] = ra;
        s_n[core] = s_n[core] + 2;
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
        /* Every 211 us, about 4.7 kHz: a prime period, so the samples do not lock onto a loop of the drawing. */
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
        if (!s_pc[0] || !s_pc[1]) {  /* neither kept, so the next start tries again */
            heap_caps_free(s_pc[0]);
            heap_caps_free(s_pc[1]);
            s_pc[0] = s_pc[1] = NULL;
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

/* ---------------------------------------------------------------------------------------- the timeline (FQ_TL) */

#define TL_MAX 65536

typedef struct {
    uint32_t us;
    const char *tag;
    void *task;           /* a value's event holds the value here */
    uint32_t core_phase;  /* core << 1 | phase (1 begin, 0 end), or core << 1 | TL_VALUE */
} tl_event_t;

#define TL_VALUE 0x100u

static tl_event_t *s_tl;
static volatile uint32_t s_tl_n;
static volatile bool s_tl_on;

static void tl_put(const char *tag, void *task, uint32_t phase)
{
    const uint32_t i = __atomic_fetch_add(&s_tl_n, 1, __ATOMIC_RELAXED);
    if (i < TL_MAX) {
        s_tl[i] = (tl_event_t){.us = (uint32_t)esp_timer_get_time(), .tag = tag, .task = task,
                               .core_phase = (uint32_t)esp_cpu_get_core_id() << 1 | phase};
    }
}

void bsp_tl_rec(const char *tag, int phase)
{
    if (s_tl_on) {
        tl_put(tag, xTaskGetCurrentTaskHandle(), phase != 0);
    }
}

void bsp_tl_val(const char *tag, uint32_t value)
{
    if (s_tl_on) {
        tl_put(tag, (void *)(uintptr_t)value, TL_VALUE);
    }
}

bool bsp_tl_start(void)
{
    if (!s_tl) {
        s_tl = heap_caps_malloc(TL_MAX * sizeof(tl_event_t), MALLOC_CAP_SPIRAM);
        if (!s_tl) {
            return false;
        }
    }
    s_tl_n = 0;
    s_tl_on = true;
    return true;
}

void bsp_tl_stop(void)
{
    s_tl_on = false;
}

int bsp_tl_events(const uint32_t **words)
{
    *words = (const uint32_t *)s_tl;
    const uint32_t n = s_tl_n;
    return s_tl ? (int)(n < TL_MAX ? n : TL_MAX) : 0;
}
