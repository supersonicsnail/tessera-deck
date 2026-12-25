#pragma once
/* The panel's side of the Wi-Fi link: a TCP server on port 5747, one Noise session per paired device (docs/WIFI.md). */
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LINK_PORT 5747
#define LINK_FRAME_MAX 4096 /* plain bytes per message */

/* Starts listening once (later calls do nothing). The tasks run on core 1. */
void link_server_start(uint16_t port);
int link_server_online(void); /* open sessions */
/* Ends every session of a device, after the store changed: it was forgotten, or paired again. */
void link_server_drop(const uint8_t id[8]);
bool link_server_device_online(const uint8_t id[8]);

#ifdef __cplusplus
}
#endif
