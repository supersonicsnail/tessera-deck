#pragma once
/* The console lines of the Wi-Fi link (docs/WIFI.md): AD_WIFI_SET/CLEAR/STATUS and AD_LINK_PAIR/FORGET/LIST. */
#include <stdbool.h>
#include <stddef.h>

#include "cJSON.h"

#ifdef __cplusplus
extern "C" {
#endif

/* True when the line was one of these (answered with link_printf; the caller flushes). */
bool link_command(const char *line);
/* get_info's Wi-Fi fields: wifi, link, devices, linkPort. */
void link_add_info(cJSON *reply);
/* One line for the About sheet: the panel's network and whether a computer is on the Wi-Fi link. Never the password.
 * ui.cpp has a weak empty one, so the native UI tests build without the Wi-Fi code. */
void link_wifi_line(char *out, size_t size);

#ifdef __cplusplus
}
#endif
