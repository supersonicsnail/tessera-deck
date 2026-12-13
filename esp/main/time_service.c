#include "time_service.h"

#include <stdio.h>
#include <stdlib.h>
#include <sys/time.h>
#include <time.h>

#include "esp_log.h"
#include "nvs.h"

static const char *TAG = "fq_time";
#define NAMESPACE "time"
static int s_offset = TIME_OFFSET_UNKNOWN;  /* minutes east of UTC */
static int s_night_from, s_night_to, s_night_level = 30;  /* from == to: no night hours */
static char s_date_text[24] = "";
static char s_time_text[12] = "--:--";
static bool s_12h;

void time_service_set_12h(bool twelve)
{
    s_12h = twelve;
}

static int month_days(int year, int month)
{
    static const int days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    const bool leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
    return month == 2 && leap ? 29 : days[month - 1];
}

/* A fixed offset as a POSIX zone: "LOC-05:30" is 5 h 30 east of UTC (POSIX counts west). Daylight saving is the
 * computer's business: it sends its new offset with the time when the clocks change. */
static void use_zone(int offset)
{
    char zone[16] = "UTC0";
    if (offset != TIME_OFFSET_UNKNOWN) {
        const int west = -offset, size = west < 0 ? -west : west;
        snprintf(zone, sizeof(zone), "LOC%c%02d:%02d", west < 0 ? '-' : '+', size / 60, size % 60);
    }
    setenv("TZ", zone, 1);
    tzset();
}

static void keep_i16(const char *key, int value)
{
    nvs_handle_t handle;
    if (nvs_open(NAMESPACE, NVS_READWRITE, &handle) != ESP_OK) return;
    int16_t stored = 0;
    if (nvs_get_i16(handle, key, &stored) != ESP_OK || stored != value) {
        if (nvs_set_i16(handle, key, (int16_t)value) == ESP_OK) nvs_commit(handle);
    }
    nvs_close(handle);
}

esp_err_t time_service_init(void)
{
    nvs_handle_t handle;
    if (nvs_open(NAMESPACE, NVS_READONLY, &handle) == ESP_OK) {
        int16_t value = 0;
        if (nvs_get_i16(handle, "utc_off", &value) == ESP_OK && value >= -14 * 60 && value <= 14 * 60) s_offset = value;
        if (nvs_get_i16(handle, "night_from", &value) == ESP_OK && value >= 0 && value < 1440) s_night_from = value;
        if (nvs_get_i16(handle, "night_to", &value) == ESP_OK && value >= 0 && value < 1440) s_night_to = value;
        if (nvs_get_i16(handle, "night_lvl", &value) == ESP_OK && value >= 1 && value <= 100) s_night_level = value;
        nvs_close(handle);
    }
    /* Without a known zone the panel keeps the computer's local time as if it were UTC: exactly what the computer
     * showed, in every country. */
    use_zone(s_offset);
    ESP_LOGI(TAG, "Time service ready; zone %s", s_offset == TIME_OFFSET_UNKNOWN ? "not known yet" : getenv("TZ"));
    return ESP_OK;
}

bool time_service_zone_known(void)
{
    return s_offset != TIME_OFFSET_UNKNOWN;
}

void time_service_network_synced(void)
{
    ESP_LOGI(TAG, "Network time set");
}

/* False until the PC has set a plausible time (the chip starts in 1970). */
static bool local_time(struct tm *out_time)
{
    time_t now = 0;
    time(&now);
    return now >= 1700000000 && localtime_r(&now, out_time) != NULL;
}

bool time_service_set_from_host(int year, int month, int day, int hour, int minute, int second, int utc_offset_min)
{
    if (utc_offset_min != TIME_OFFSET_UNKNOWN && (utc_offset_min < -14 * 60 || utc_offset_min > 14 * 60)) {
        ESP_LOGW(TAG, "Rejected a UTC offset of %d minutes", utc_offset_min);
        return false;
    }
    if (year < 2024 || month < 1 || month > 12 || day < 1 || day > month_days(year, month) ||
        hour < 0 || hour > 23 || minute < 0 || minute > 59 || second < 0 || second > 59) {
        ESP_LOGW(TAG, "Rejected an invalid time from the PC: %04d-%02d-%02d %02d:%02d", year, month, day, hour, minute);
        return false;
    }
    struct tm tm_set = {0};
    tm_set.tm_year = year - 1900;
    tm_set.tm_mon = month - 1;
    tm_set.tm_mday = day;
    tm_set.tm_hour = hour;
    tm_set.tm_min = minute;
    tm_set.tm_sec = second;
    tm_set.tm_isdst = 0;
    /* The local time as if it were UTC, then the offset taken off: real UTC when the offset is known. */
    use_zone(TIME_OFFSET_UNKNOWN);
    const time_t as_utc = mktime(&tm_set);
    if (utc_offset_min != s_offset && utc_offset_min != TIME_OFFSET_UNKNOWN) keep_i16("utc_off", utc_offset_min);
    s_offset = utc_offset_min;
    use_zone(s_offset);
    struct timeval tv = { .tv_sec = as_utc - (s_offset == TIME_OFFSET_UNKNOWN ? 0 : s_offset * 60), .tv_usec = 0 };
    settimeofday(&tv, NULL);
    ESP_LOGI(TAG, "Time set from the PC: %04d-%02d-%02d %02d:%02d", year, month, day, hour, minute);
    return true;
}

int time_service_today(void)
{
    struct tm tm_now = {0};
    if (!local_time(&tm_now)) return 0;
    return (tm_now.tm_year + 1900) * 10000 + (tm_now.tm_mon + 1) * 100 + tm_now.tm_mday;
}

const char *time_service_date_text(void)
{
    static const char *weekdays[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
    static const char *months[] = {
        "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"
    };
    struct tm tm_now = {0};
    if (!local_time(&tm_now)) {
        return "Clock not set";
    }
    snprintf(s_date_text, sizeof(s_date_text), "%s %d %s %d", weekdays[tm_now.tm_wday],
             tm_now.tm_mday, months[tm_now.tm_mon], tm_now.tm_year + 1900);
    return s_date_text;
}

const char *time_service_time_text(void)
{
    struct tm tm_now = {0};
    if (!local_time(&tm_now)) {
        return "--:--";
    }
    if (s_12h) {
        snprintf(s_time_text, sizeof(s_time_text), "%d:%02d", tm_now.tm_hour % 12 ? tm_now.tm_hour % 12 : 12, tm_now.tm_min);
    } else {
        snprintf(s_time_text, sizeof(s_time_text), "%02d:%02d", tm_now.tm_hour, tm_now.tm_min);
    }
    return s_time_text;
}

int time_service_minute_of_day(void)
{
    struct tm tm_now = {0};
    return local_time(&tm_now) ? tm_now.tm_hour * 60 + tm_now.tm_min : -1;
}

void time_service_set_night(int from_min, int to_min, int level)
{
    if (from_min < 0 || from_min >= 1440 || to_min < 0 || to_min >= 1440 || level < 1 || level > 100) return;
    s_night_from = from_min;
    s_night_to = to_min;
    s_night_level = level;
    keep_i16("night_from", from_min);
    keep_i16("night_to", to_min);
    keep_i16("night_lvl", level);
}

int time_service_night_level(void)
{
    const int now = time_service_minute_of_day();
    if (now < 0 || s_night_from == s_night_to) return -1;
    const bool night = s_night_from < s_night_to ? now >= s_night_from && now < s_night_to
                                                 : now >= s_night_from || now < s_night_to;
    return night ? s_night_level : -1;
}

const char *time_service_meridiem(void)
{
    struct tm tm_now = {0};
    if (!s_12h || !local_time(&tm_now)) {
        return "";
    }
    return tm_now.tm_hour < 12 ? "AM" : "PM";
}
