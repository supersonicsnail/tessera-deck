#pragma once
/* Paired devices and the Wi-Fi network, in NVS (namespace "link"). Keys are written, never read back out. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "host_link.h"

#ifdef __cplusplus
extern "C" {
#endif

#define LINK_DEVICES_MAX 4
#define LINK_ID_LEN 8
#define LINK_NAME_MAX 24
#define LINK_SSID_MAX 32
#define LINK_PASSWORD_MAX 64

typedef struct {
    uint8_t id[LINK_ID_LEN];
    uint8_t role; /* link_role_t */
    char name[LINK_NAME_MAX + 1];
    uint8_t key[32];
    uint8_t used;
} link_device_t;

typedef struct {
    char ssid[LINK_SSID_MAX + 1];
    char password[LINK_PASSWORD_MAX + 1];
} link_wifi_t;

void link_store_load(void); /* once, after nvs_flash_init */
/* A copy of a paired device by id (with its key), or false. */
bool link_store_find(const uint8_t id[LINK_ID_LEN], link_device_t *out);
/* Whether this copy still says how the device is paired: not forgotten since, nor paired again with another key or role. */
bool link_store_current(const link_device_t *device);
/* Adds, or replaces a device with the same id. ESP_ERR_NO_MEM when all four places are taken. */
esp_err_t link_store_pair(const link_device_t *device);
esp_err_t link_store_forget(const uint8_t id[LINK_ID_LEN]); /* ESP_ERR_NOT_FOUND when unknown; still paired after any other error */
int link_store_devices(link_device_t out[LINK_DEVICES_MAX]); /* the paired ones, keys zeroed */
bool link_store_has_role(int role);                          /* a paired device of this role (LINK_ROLE_PC...) */
bool link_store_wifi(link_wifi_t *out);                      /* false when no network is set */
esp_err_t link_store_set_wifi(const link_wifi_t *wifi);
esp_err_t link_store_clear_wifi(void);

#ifdef __cplusplus
}
#endif
