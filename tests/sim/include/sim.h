/* The virtual panel's own services, used by the stand-ins for ESP-IDF in tests/sim/include. Not firmware code. */
#pragma once
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
int64_t sim_now_us(void);                 /* the panel's clock: microseconds since boot, virtual (see sim_runtime.cpp) */
void sim_sleep_us(int64_t us);            /* waits `us` of panel time */
void sim_sleep_until_us(int64_t target);  /* absolute panel time */
void sim_trace(const char *event, const char *json_fields_fmt, ...);  /* one line in trace.jsonl */
void sim_count(const char *name, int64_t add);                       /* a counter in the `state` answer */
const char *sim_dir(void);                /* the panel's flash and settings live here between restarts */
void sim_restart(const char *reason) __attribute__((noreturn));     /* exit(42); the supervisor starts it again */
uint32_t sim_reset_reason(void);          /* esp_reset_reason_t of this boot, from the supervisor */
void sim_backlight_written(uint8_t level);
void sim_panel_power_written(uint8_t value);
bool sim_fault(const char *name);         /* one-shot fault armed by the control socket or SIM_FAULTS */
#ifdef __cplusplus
}
#endif
