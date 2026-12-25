#pragma once
/* Where the console's lines come from and where its answers go: the USB console and up to four Wi-Fi sessions
 * (docs/WIFI.md, "Which link carries what"). Portable: the virtual panel builds it too. */
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define HOST_LINK_USB 0
#define HOST_LINK_SESSIONS 4                 /* slots 1..4 */
#define HOST_LINK_SOURCES (1 + HOST_LINK_SESSIONS)
#define HOST_LINK_GONE (-2)                  /* host_link_read: the source of a half-read line went away */
#define HOST_LINK_IDLE_US (6LL * 1000000)    /* a device that sent nothing for this long is gone */

typedef enum {
    HOST_LINK_REPLY,   /* the source of the line being handled; nobody when that session has ended */
    HOST_LINK_CONTROL, /* key presses, wake, brightness: USB if it spoke lately, else the last pc session */
    HOST_LINK_T3,      /* T3 screen touches: the link that last sent AD_T3 */
} host_link_dest_t;

typedef enum { LINK_ROLE_PC = 0, LINK_ROLE_SERVER = 1 } link_role_t;

typedef void (*host_link_usb_write_t)(const char *data, size_t len);
typedef int (*host_link_usb_read_t)(uint8_t *buffer, size_t size);
/* Sends to the device in `slot`, but only while its session is still `session` (host_link_session_open). */
typedef void (*host_link_send_t)(int slot, uint32_t session, const uint8_t *data, size_t len);

void host_link_init(host_link_usb_read_t usb_read, host_link_usb_write_t usb_write);

/* Bytes of one source. At a line start it may switch to another source; inside a line it stays with the one it had.
 * Returns the count (0 when nothing came within ~5 ms), or HOST_LINK_GONE. */
int host_link_read(uint8_t *buffer, size_t size, bool line_start);
int host_link_source(void);            /* the source of the line being read */
/* The session of the line being read: 0 for USB, else a number no other session has had since the start. An upload
 * belongs to the session that began it. */
uint32_t host_link_source_session(void);
bool host_link_session_live(uint32_t session);  /* still open; USB (0) always is */
/* Another device's bytes wait behind the line being read. A half line that stops there would hold them up for good. */
bool host_link_others_waiting(void);
bool host_link_source_is_pc(void);     /* USB or a pc device: what may change layouts, Wi-Fi, pairing, firmware */
/* Whether the current source may send this line; otherwise the console answers "<COMMAND> DENIED". */
bool host_link_allowed(const char *line);
/* A complete line the current source may send was read: notes the time, and who sends the T3 screen. */
void host_link_note_line(const char *line);

/* The console's output: printf into a buffer, then flush it to one destination. */
int link_printf(const char *format, ...) __attribute__((format(printf, 1, 2)));
void host_link_flush(void);                       /* to HOST_LINK_REPLY */
void host_link_flush_to(host_link_dest_t dest);
const char *host_link_control_name(void);         /* "usb" or "wifi" */

/* For link_server.c: a session in slot 1..4 opens, delivers bytes, and closes. */
uint32_t host_link_session_open(int slot, link_role_t role, host_link_send_t send);  /* its number, 0: not opened */
/* Blocks (in small sleeps) while the slot's buffer is full; false when the slot was closed meanwhile. */
bool host_link_session_deliver(int slot, const uint8_t *data, size_t len);
void host_link_session_close(int slot);
/* esp_timer time of the last byte from any session, open or closed since; 0 before the first. */
int64_t host_link_last_heard(void);
/* A computer spoke over USB in the last HOST_LINK_IDLE_US. */
bool host_link_usb_active(void);
int64_t host_link_session_heard(int slot);  /* esp_timer time of its last byte, 0 when closed */

#ifdef __cplusplus
}
#endif
