#pragma once
/* The console lines of the Wi-Fi link (docs/WIFI.md): AD_WIFI_SET/CLEAR/STATUS/SCAN/NETWORKS and AD_LINK_PAIR/FORGET/LIST. */
#include <stdbool.h>
#include <stddef.h>

#include "cJSON.h"

#ifdef __cplusplus
extern "C" {
#endif

/* True when the line was one of these (answered with link_printf; the caller flushes). */
bool link_command(const char *line);
/* Prints the object as one line (link_printf; the caller flushes), then deletes it. */
void link_print_json(cJSON *object);
/* get_info's Wi-Fi fields: wifi, link, devices, linkPort, wifiScan. */
void link_add_info(cJSON *reply);
/* One line for the About sheet: the panel's address and network, and whether a device uses the link. Never the
 * password. Returns the wifi_svc_state_t. ui.cpp has a weak empty one (-1), so the native UI tests build without
 * the Wi-Fi code. */
int link_wifi_line(char *out, size_t size);

#ifdef __cplusplus
}
#endif
