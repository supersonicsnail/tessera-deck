#include "host_link.h"

#include <stdio.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#define RING_SIZE 8192
#define OUT_SIZE 16384

static const char *TAG = "host_link";

typedef struct {
    bool open;
    link_role_t role;
    uint32_t generation;           /* bumped on every open and close: a reader can tell its session went away */
    uint8_t *ring;
    size_t head, count;
    int64_t heard_us;              /* last byte */
    int64_t line_us;               /* last whole line */
    void (*send)(int slot, const uint8_t *data, size_t len);
} session_t;

static SemaphoreHandle_t s_lock;
static session_t s_sessions[HOST_LINK_SOURCES]; /* [0] unused: USB */
static host_link_usb_read_t s_usb_read;
static host_link_usb_write_t s_usb_write;
static int s_current = HOST_LINK_USB;
static uint32_t s_current_generation;
static int s_next_slot = 1;   /* round robin between sessions at line starts */
static int64_t s_usb_line_us; /* last whole line from USB */
static int64_t s_heard_us;    /* last byte from any session */
static int s_t3_slot = -1;    /* the source that last sent AD_T3 (-1: none yet) */
static char *s_out;
static size_t s_out_len;
static bool s_out_overflow;

void host_link_init(host_link_usb_read_t usb_read, host_link_usb_write_t usb_write)
{
    s_usb_read = usb_read;
    s_usb_write = usb_write;
    s_lock = xSemaphoreCreateMutex();
    s_out = (char *)heap_caps_malloc(OUT_SIZE, MALLOC_CAP_SPIRAM);
    for (int i = 1; i < HOST_LINK_SOURCES; ++i) s_sessions[i].ring = (uint8_t *)heap_caps_malloc(RING_SIZE, MALLOC_CAP_SPIRAM);
}

static size_t take(session_t *session, uint8_t *buffer, size_t size)
{
    size_t n = 0;
    while (n < size && session->count) {
        buffer[n++] = session->ring[session->head];
        session->head = (session->head + 1) % RING_SIZE;
        session->count--;
    }
    return n;
}

int host_link_read(uint8_t *buffer, size_t size, bool line_start)
{
    if (!line_start && s_current != HOST_LINK_USB) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        session_t *session = &s_sessions[s_current];
        if (!session->open || session->generation != s_current_generation) {
            xSemaphoreGive(s_lock);
            s_current = HOST_LINK_USB;
            return HOST_LINK_GONE;
        }
        const size_t n = take(session, buffer, size);
        xSemaphoreGive(s_lock);
        if (!n) vTaskDelay(pdMS_TO_TICKS(2) ? pdMS_TO_TICKS(2) : 1);
        return (int)n;
    }
    if (line_start) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        for (int tried = 0; tried < HOST_LINK_SESSIONS; ++tried) {
            const int slot = s_next_slot;
            s_next_slot = s_next_slot % HOST_LINK_SESSIONS + 1;
            session_t *session = &s_sessions[slot];
            if (session->open && session->count) {
                s_current = slot;
                s_current_generation = session->generation;
                const size_t n = take(session, buffer, size);
                xSemaphoreGive(s_lock);
                return (int)n;
            }
        }
        xSemaphoreGive(s_lock);
        s_current = HOST_LINK_USB;
    }
    return s_usb_read ? s_usb_read(buffer, size) : 0;
}

int host_link_source(void) { return s_current; }

bool host_link_others_waiting(void)
{
    bool waiting = false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int slot = 1; slot < HOST_LINK_SOURCES; ++slot)
        waiting |= slot != s_current && s_sessions[slot].open && s_sessions[slot].count > 0;
    xSemaphoreGive(s_lock);
    return waiting;
}

bool host_link_source_is_pc(void)
{
    return s_current == HOST_LINK_USB || s_sessions[s_current].role == LINK_ROLE_PC;
}

/* What the Zima server's T3 bridge needs, and nothing that changes the PC's keys, the Wi-Fi or the firmware. */
bool host_link_allowed(const char *line)
{
    if (host_link_source_is_pc()) return true;
    static const char *const server_lines[] = {"AD_T3 ", "AD_T3_DETAIL ", "AD_T3_TEXT ", "AD_T3_TILE ", "AD_PING", "AD_NOTIFY ",
                                               "AD_WIFI_STATUS", "AD_LINK_LIST", "{\"cmd\":\"get_info\"}"};
    for (size_t i = 0; i < sizeof(server_lines) / sizeof(server_lines[0]); ++i)
        if (strncmp(line, server_lines[i], strlen(server_lines[i])) == 0) return true;
    return false;
}

void host_link_note_line(const char *line)
{
    const int64_t now = esp_timer_get_time();
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_current == HOST_LINK_USB) s_usb_line_us = now;
    else s_sessions[s_current].line_us = now;
    if (strncmp(line, "AD_T3", 5) == 0) s_t3_slot = s_current;
    xSemaphoreGive(s_lock);
}

int link_printf(const char *format, ...)
{
    if (!s_out) return 0;
    va_list args;
    va_start(args, format);
    const int n = vsnprintf(s_out + s_out_len, OUT_SIZE - s_out_len, format, args);
    va_end(args);
    if (n < 0) return n;
    if ((size_t)n >= OUT_SIZE - s_out_len) {
        s_out[s_out_len] = '\0'; /* drop the line that does not fit rather than send half of it */
        s_out_overflow = true;
        return 0;
    }
    s_out_len += (size_t)n;
    return n;
}

/* The slot a destination means right now; HOST_LINK_USB when it has no open session. Called with s_lock held. */
static int resolve(host_link_dest_t dest)
{
    const int64_t now = esp_timer_get_time();
    if (dest == HOST_LINK_REPLY) return s_current != HOST_LINK_USB && s_sessions[s_current].open ? s_current : HOST_LINK_USB;
    if (dest == HOST_LINK_T3 && s_t3_slot > 0 && s_sessions[s_t3_slot].open) return s_t3_slot;
    if (dest == HOST_LINK_T3 && s_t3_slot == HOST_LINK_USB) return HOST_LINK_USB;
    /* control: USB when a host spoke there lately, else the pc session that spoke last */
    if (s_usb_line_us && now - s_usb_line_us < HOST_LINK_IDLE_US) return HOST_LINK_USB;
    int best = HOST_LINK_USB;
    for (int slot = 1; slot < HOST_LINK_SOURCES; ++slot) {
        const session_t *session = &s_sessions[slot];
        if (session->open && session->role == LINK_ROLE_PC && (best == HOST_LINK_USB || session->line_us > s_sessions[best].line_us))
            best = slot;
    }
    return best;
}

const char *host_link_control_name(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const int slot = resolve(HOST_LINK_CONTROL);
    xSemaphoreGive(s_lock);
    return slot == HOST_LINK_USB ? "usb" : "wifi";
}

void host_link_flush_to(host_link_dest_t dest)
{
    if (s_out_overflow) {
        ESP_LOGW(TAG, "console output over %d bytes was dropped", OUT_SIZE);
        s_out_overflow = false;
    }
    if (!s_out_len) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const int slot = resolve(dest);
    void (*send)(int, const uint8_t *, size_t) = slot != HOST_LINK_USB ? s_sessions[slot].send : NULL;
    xSemaphoreGive(s_lock);
    if (send) send(slot, (const uint8_t *)s_out, s_out_len);
    else if (s_usb_write) s_usb_write(s_out, s_out_len);
    s_out_len = 0;
}

void host_link_flush(void) { host_link_flush_to(HOST_LINK_REPLY); }

void host_link_session_open(int slot, link_role_t role, void (*send)(int slot, const uint8_t *data, size_t len))
{
    if (slot < 1 || slot >= HOST_LINK_SOURCES) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    session_t *session = &s_sessions[slot];
    session->open = session->ring != NULL;
    session->role = role;
    session->generation++;
    session->head = session->count = 0;
    session->heard_us = session->line_us = esp_timer_get_time();
    session->send = send;
    xSemaphoreGive(s_lock);
}

bool host_link_session_deliver(int slot, const uint8_t *data, size_t len)
{
    if (slot < 1 || slot >= HOST_LINK_SOURCES) return false;
    session_t *session = &s_sessions[slot];
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const uint32_t generation = session->generation;
    session->heard_us = s_heard_us = esp_timer_get_time();
    xSemaphoreGive(s_lock);
    while (len) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        if (!session->open || session->generation != generation) {
            xSemaphoreGive(s_lock);
            return false;
        }
        while (len && session->count < RING_SIZE) {
            session->ring[(session->head + session->count) % RING_SIZE] = *data++;
            session->count++;
            len--;
        }
        xSemaphoreGive(s_lock);
        if (len) vTaskDelay(pdMS_TO_TICKS(5) ? pdMS_TO_TICKS(5) : 1); /* the console is busy (an image upload) */
    }
    return true;
}

void host_link_session_close(int slot)
{
    if (slot < 1 || slot >= HOST_LINK_SOURCES) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    session_t *session = &s_sessions[slot];
    session->open = false;
    session->generation++;
    session->count = 0;
    session->send = NULL;
    if (s_t3_slot == slot) s_t3_slot = -1;
    xSemaphoreGive(s_lock);
}

int64_t host_link_last_heard(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const int64_t heard = s_heard_us;
    xSemaphoreGive(s_lock);
    return heard;
}

bool host_link_usb_active(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const bool active = s_usb_line_us && esp_timer_get_time() - s_usb_line_us < HOST_LINK_IDLE_US;
    xSemaphoreGive(s_lock);
    return active;
}

int64_t host_link_session_heard(int slot)
{
    if (slot < 1 || slot >= HOST_LINK_SOURCES) return 0;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const int64_t heard = s_sessions[slot].open ? s_sessions[slot].heard_us : 0;
    xSemaphoreGive(s_lock);
    return heard;
}
