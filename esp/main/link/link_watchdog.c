#include "link_watchdog.h"

#include <string.h>

void link_watchdog_arm(link_watchdog_t *watchdog, int64_t now) { watchdog->alive_us = now; }

void link_watchdog_alive(link_watchdog_t *watchdog, int64_t when)
{
    if (when > watchdog->alive_us) watchdog->alive_us = when;
    watchdog->resets = 0;
}

bool link_watchdog_silent(const link_watchdog_t *watchdog, int64_t now)
{
    return now - watchdog->alive_us >= LINK_WATCHDOG_SILENT_US;
}

link_watchdog_action_t link_watchdog_dead(link_watchdog_t *watchdog, int64_t now, bool may_restart)
{
    int old = 0;
    while (old < watchdog->resets && now - watchdog->reset_us[old] > LINK_WATCHDOG_WINDOW_US) ++old;
    watchdog->resets -= old;
    memmove(watchdog->reset_us, watchdog->reset_us + old, (size_t)watchdog->resets * sizeof(watchdog->reset_us[0]));
    if (watchdog->resets >= LINK_WATCHDOG_RESETS) {
        watchdog->resets = 0; /* after the restart or the wait it starts over */
        return may_restart ? LINK_WATCHDOG_RESTART : LINK_WATCHDOG_WAIT;
    }
    watchdog->reset_us[watchdog->resets++] = now;
    return LINK_WATCHDOG_RESET;
}
