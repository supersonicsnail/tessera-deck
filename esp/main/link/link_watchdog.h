#pragma once
/* When a Wi-Fi link that says "connected" is really dead, and what to do about it (docs/WIFI.md, "When the Wi-Fi chip
 * hangs"). Portable and without tasks or timers of its own: wifi_service.c and the virtual panel both drive it. */
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LINK_WATCHDOG_SILENT_US (30LL * 1000000)       /* no byte from any device for this long: ask the network */
#define LINK_WATCHDOG_WINDOW_US (10LL * 60 * 1000000)  /* resets older than this no longer count */
#define LINK_WATCHDOG_RESETS 3                         /* resets without a working link before the panel restarts */

typedef enum {
    LINK_WATCHDOG_RESET,   /* reset the Wi-Fi chip */
    LINK_WATCHDOG_RESTART, /* that did not help LINK_WATCHDOG_RESETS times: restart the panel */
    LINK_WATCHDOG_WAIT,    /* as RESTART, but a restart would hurt or not help: leave Wi-Fi alone for a while */
} link_watchdog_action_t;

typedef struct {
    int64_t alive_us;                       /* the last proof that the link carries data */
    int64_t reset_us[LINK_WATCHDOG_RESETS]; /* resets since then, oldest first */
    int resets;
} link_watchdog_t;

/* A new address: 30 quiet seconds count from here. Earlier resets still count until the link has carried data. */
void link_watchdog_arm(link_watchdog_t *watchdog, int64_t now);
/* Bytes from a paired device, or an answer from the router: the link works, and earlier resets are forgiven. */
void link_watchdog_alive(link_watchdog_t *watchdog, int64_t when);
/* True after 30 s without either. A sleeping laptop looks the same, so the caller asks the router before it acts. */
bool link_watchdog_silent(const link_watchdog_t *watchdog, int64_t now);
/* The link is dead. RESET is counted. `may_restart`: Wi-Fi worked since the panel started (else a restart changes
 * nothing, and a broken chip would restart it forever) and no computer is using the panel over USB. */
link_watchdog_action_t link_watchdog_dead(link_watchdog_t *watchdog, int64_t now, bool may_restart);

#ifdef __cplusplus
}
#endif
