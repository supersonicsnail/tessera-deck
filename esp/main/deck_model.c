#include "deck_model.h"

/* Big tables that are not on any hot path go to PSRAM (EXT_RAM_BSS_ATTR, zero-initialised only): internal RAM is
 * where the draw stripes and the console task's stack must fit. When it ran out (the page cache added 36 KB here),
 * that stack landed in the slow RTC RAM and the console, so the host link, ran about 25 times slower. */
#if __has_include("esp_attr.h")
#include "esp_attr.h"
#endif
#ifndef EXT_RAM_BSS_ATTR
#define EXT_RAM_BSS_ATTR
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static const char *TAG = "deck_model";

/* ---- The lock ----------------------------------------------------------------------------------- */
static SemaphoreHandle_t s_lock;

static void model_lock(void)
{
    if (s_lock) xSemaphoreTake(s_lock, portMAX_DELAY);
}

static void model_unlock(void)
{
    if (s_lock) xSemaphoreGive(s_lock);
}

/* Short accessors: run statements, copy a variable, or copy it and leave `empty` behind, under the lock. */
#define LOCKED(...) do { model_lock(); __VA_ARGS__; model_unlock(); } while (0)
#define LOCKED_GET(var) ({ model_lock(); __typeof__(var) value_ = (var); model_unlock(); value_; })
#define LOCKED_TAKE(var, empty) \
    ({ model_lock(); __typeof__(var) value_ = (var); (var) = (empty); model_unlock(); value_; })

/* Stores `next` over `kept` and bumps the version, only when they differ. Both must be zeroed before they are filled,
 * padding included. Called with the lock held. */
static void keep_if_changed(void *kept, const void *next, size_t size, uint32_t *version)
{
    if (memcmp(kept, next, size) == 0) return;
    memcpy(kept, next, size);
    ++*version;
}

/* Copies the first `max_out` of a list's items; returns how many. */
static int copy_list(void *out, int max_out, const void *items, const int *item_count, size_t item_size)
{
    if (!out) return 0;
    model_lock();
    const int count = *item_count < max_out ? *item_count : max_out;
    if (count > 0) memcpy(out, items, item_size * (size_t)count);
    model_unlock();
    return count;
}

/* A bounded queue over an array of `size` entries. */
typedef struct {
    int head, count;
} queue_t;

/* The slot for a new entry; a full queue drops its oldest. */
static int queue_push(queue_t *queue, int size)
{
    if (queue->count == size) {
        queue->head = (queue->head + 1) % size;
        --queue->count;
    }
    return (queue->head + queue->count++) % size;
}

/* The slot of the oldest entry, which leaves the queue. The queue must not be empty. */
static int queue_pop(queue_t *queue, int size)
{
    const int slot = queue->head;
    queue->head = (queue->head + 1) % size;
    --queue->count;
    return slot;
}

/* ---- Text --------------------------------------------------------------------------------------- */
/* How many bytes of the text fit in `room` without cutting a UTF-8 character. */
static size_t fitting_length(const char *text, size_t room)
{
    size_t length = strlen(text);
    if (length <= room) return length;
    length = room;
    while (length > 0 && ((unsigned char)text[length] & 0xC0) == 0x80) --length;
    return length;
}

/* Copies what fits and always ends it. LVGL does not render control characters, so they become spaces. */
static void copy_text(char *dst, size_t dst_size, const char *src)
{
    if (!dst || !dst_size || !src) return;
    const size_t length = fitting_length(src, dst_size - 1);
    for (size_t i = 0; i < length; ++i) dst[i] = (unsigned char)src[i] < 0x20 ? ' ' : src[i];
    dst[length] = '\0';
}
#define COPY_TEXT(array, src) copy_text(array, sizeof(array), src)

static int index_of(const char *text, const char *const *names, int count)
{
    for (int i = 0; i < count; ++i)
        if (!strcmp(text, names[i])) return i;
    return -1;
}
#define INDEX_OF(text, names) index_of(text, names, (int)(sizeof(names) / sizeof((names)[0])))

/* ---- JSON fields -------------------------------------------------------------------------------- */
/* Parses the text and gives it to `read`; false when it is not JSON or `read` refuses it. */
static bool read_json(const char *text, bool (*read)(const cJSON *json))
{
    cJSON *json = cJSON_Parse(text);
    const bool ok = json && read(json);
    cJSON_Delete(json);
    return ok;
}

static const cJSON *field(const cJSON *item, const char *key)
{
    return cJSON_GetObjectItemCaseSensitive(item, key);
}

static const char *text_of(const cJSON *item, const char *key)
{
    const cJSON *value = field(item, key);
    return cJSON_IsString(value) ? value->valuestring : "";
}
#define COPY_FIELD(array, item, key) COPY_TEXT(array, text_of(item, key))

static bool is_true(const cJSON *item, const char *key)
{
    return cJSON_IsTrue(field(item, key));
}

static bool is_one(const cJSON *item, const char *key)
{
    const cJSON *value = field(item, key);
    return cJSON_IsNumber(value) && value->valueint == 1;
}

static bool is_true_or_one(const cJSON *item, const char *key)
{
    return is_true(item, key) || is_one(item, key);
}

/* 0..100, clamped; 0 when it is not a number. */
static uint8_t percent_of(const cJSON *item, const char *key)
{
    const cJSON *value = field(item, key);
    if (!cJSON_IsNumber(value) || value->valuedouble < 0) return 0;
    return (uint8_t)(value->valuedouble > 100 ? 100 : value->valuedouble);
}

/* A whole number from low to high; false for anything else. */
static bool whole_number(const cJSON *value, int low, int high, int *out)
{
    if (!cJSON_IsNumber(value) || value->valuedouble != (double)value->valueint || value->valueint < low ||
        value->valueint > high)
        return false;
    *out = value->valueint;
    return true;
}

/* The same for a field that may be missing. */
static bool whole_or(const cJSON *item, const char *key, int low, int high, int missing, int *out)
{
    const cJSON *value = field(item, key);
    *out = missing;
    return !value || whole_number(value, low, high, out);
}

/* A field that is 0, 1 or missing (false). */
static bool bit_of(const cJSON *item, const char *key, bool *out)
{
    int value;
    const bool ok = whole_or(item, key, 0, 1, 0, &value);
    *out = value != 0;
    return ok;
}

/* "RRGGBB" or "#RRGGBB". A missing color leaves `out` as it is; false for anything else. */
static bool color_of(const cJSON *item, const char *key, uint32_t *out)
{
    const cJSON *value = field(item, key);
    if (!value) return true;
    if (!cJSON_IsString(value)) return false;
    const char *text = value->valuestring;
    while (*text == ' ') ++text;
    if (*text == '#') ++text;
    if (strlen(text) != 6 || strspn(text, "0123456789abcdefABCDEF") != 6) return false;
    *out = (uint32_t)strtoul(text, NULL, 16);
    return true;
}

static bool is_list(const cJSON *value, int max)
{
    return cJSON_IsArray(value) && cJSON_GetArraySize(value) <= max;
}

/* The list under `key`, NULL when it is missing or longer than `max`. */
static const cJSON *list_of(const cJSON *json, const char *key, int max)
{
    const cJSON *list = field(json, key);
    return is_list(list, max) ? list : NULL;
}

/* Long content comes in pieces: "i" of "n". */
static bool piece_of(const cJSON *json, int max_pieces, int *index, int *pieces)
{
    const cJSON *i = field(json, "i"), *n = field(json, "n");
    if (!cJSON_IsNumber(i) || !cJSON_IsNumber(n)) return false;
    *index = i->valueint;
    *pieces = n->valueint;
    return *pieces >= 1 && *pieces <= max_pieces && *index >= 0 && *index < *pieces;
}

/* A thread's or task's handle is the host's eight hex digits: nothing that could end the JSON string it travels back
 * in. */
#define HANDLE_LENGTH 8
static bool handle_is_safe(const char *id)
{
    return strlen(id) == HANDLE_LENGTH && strspn(id, "0123456789abcdef") == HANDLE_LENGTH;
}

/* One file per area, all in this translation unit so the lock, the helpers and the state stay private. */
#include "model/keys.inc"
#include "model/layout.inc"
#include "model/panel_state.inc"
#include "model/t3.inc"
#include "model/media.inc"
#include "model/cockpit.inc"
#include "model/todo.inc"
#include "model/messages.inc"
