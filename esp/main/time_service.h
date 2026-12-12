#pragma once

#include <stdbool.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The clock: the computer sends its local time and its offset from UTC (AD_TIME). With the offset known (kept in NVS)
 * the panel runs on real UTC in that zone, so the network clock (SNTP, started by the Wi-Fi service) keeps it right
 * while no computer is there. Without an offset (an older host) it shows the computer's time as it came. */
esp_err_t time_service_init(void);
/* Returns false when the value is not a valid date and time; the clock is then left as it was. utc_offset_min is the
 * computer's offset from UTC in minutes (330 for India), or TIME_OFFSET_UNKNOWN. */
#define TIME_OFFSET_UNKNOWN (-32768)
bool time_service_set_from_host(int year, int month, int day, int hour, int minute, int second, int utc_offset_min);
/* Whether a computer has told the panel its zone: only then may a network clock set the time. */
bool time_service_zone_known(void);
/* The network clock set the time (from the SNTP callback). */
void time_service_network_synced(void);
/* Minutes since local midnight (0-1439), or -1 while the clock is not set. */
int time_service_minute_of_day(void);
/* Night hours (AD_NIGHT): from and to in minutes of the day (the window may run past midnight) and the night level in
 * percent; from == to turns them off. Kept in NVS. */
void time_service_set_night(int from_min, int to_min, int level);
/* The night level when the clock is inside the night window, else -1. */
int time_service_night_level(void);
const char *time_service_date_text(void);  /* "Tue 20 Oct 2026", or "Clock not set" */
int time_service_today(void);              /* the local day as yyyymmdd (20261020), or 0 while the clock is not set */
const char *time_service_time_text(void);  /* "14:32" or, on a 12-hour clock, "2:32"; "--:--" until set */
/* The PC's choice (AD_TIME ... 12h|24h); 24-hour until it says otherwise. */
void time_service_set_12h(bool twelve);
const char *time_service_meridiem(void);   /* "AM" or "PM" on a 12-hour clock, else "" */

#ifdef __cplusplus
}
#endif
