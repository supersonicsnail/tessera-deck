#pragma once
/* The console lines of the Wi-Fi link (docs/WIFI.md): AD_WIFI_SET/CLEAR/STATUS and AD_LINK_PAIR/FORGET/LIST. */
#include <stdbool.h>

#include "cJSON.h"

#ifdef __cplusplus
extern "C" {
#endif

/* True when the line was one of these (answered with link_printf; the caller flushes). */
bool link_command(const char *line);
/* get_info's Wi-Fi fields: wifi, link, devices, linkPort. */
void link_add_info(cJSON *reply);

#ifdef __cplusplus
}
#endif
