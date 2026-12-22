#pragma once
/* Wi-Fi through the ESP32-C5 (ESP-Hosted over SDIO), docs/WIFI.md. Off until AD_WIFI_SET stores a network: without
 * one, the hosted stack, the SDIO bus and the C5 reset pin are never touched. Ported from upstream's esphome-beta
 * (stage A), C6 -> C5. The virtual panel has its own stand-in (tests/sim/sim_wifi.cpp). */
#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "link/link_store.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    WIFI_SVC_OFF = 0,        /* no network stored, or cleared */
    WIFI_SVC_CONNECTING = 1, /* bringing up the C5, associating, or waiting for DHCP; also while retrying */
    WIFI_SVC_CONNECTED = 2,  /* has an IPv4 address */
    WIFI_SVC_FAILED = 3,     /* gave up for now; `reason` says why; may retry later */
} wifi_svc_state_t;

typedef enum {
    WIFI_REASON_NONE = 0,
    WIFI_REASON_NO_COPROCESSOR, /* no answer from the C5 within 15 s, or esp_wifi_init failed on the transport */
    WIFI_REASON_INIT,           /* esp_netif/esp_wifi setup failed for another reason */
    WIFI_REASON_NO_AP,          /* SSID not found */
    WIFI_REASON_AUTH,           /* wrong password (3 auth failures in a row) */
    WIFI_REASON_NO_IP,          /* associated but no DHCP lease within 30 s */
    WIFI_REASON_LOST,           /* was connected; reconnecting (state CONNECTING) */
    WIFI_REASON_CRASHED,        /* the boot guard turned Wi-Fi off after a crash during bring-up */
    WIFI_REASON_STORAGE,        /* NVS could not be read or written */
} wifi_svc_reason_t;

typedef struct {
    wifi_svc_state_t state;
    wifi_svc_reason_t reason;
    char ssid[LINK_SSID_MAX + 1]; /* the stored network, "" when none; never the password */
    char ip[16];                  /* dotted IPv4 when CONNECTED, else "" */
    int8_t rssi;                  /* dBm when CONNECTED, else 0; refreshed every 30 s */
    uint8_t channel;              /* when CONNECTED: 1-14 is 2.4 GHz, 36 and up 5 GHz; else 0 */
    char cp_version[16];          /* the C5's ESP-Hosted version, "" until known */
} wifi_svc_status_t;

#define WIFI_SVC_NETWORKS_MAX 20

typedef struct {
    char ssid[LINK_SSID_MAX + 1];
    int8_t rssi; /* the strongest access point of that name */
    bool locked; /* needs a password */
    bool ghz5;   /* offered at 5 GHz (too) */
} wifi_svc_network_t;

typedef enum { WIFI_SCAN_IDLE = 0, WIFI_SCAN_RUNNING, WIFI_SCAN_DONE, WIFI_SCAN_FAILED } wifi_svc_scan_t;

esp_err_t wifi_service_init(void); /* once, after nvs_flash_init and link_store_load; never blocks, never aborts */
esp_err_t wifi_service_set(const link_wifi_t *wifi); /* stores the network, then connects (or reconnects) */
esp_err_t wifi_service_clear(void);                  /* forgets the network, stops Wi-Fi, state OFF */
/* Looks for networks (about 5 s; it starts the C5 when no network is stored, and stops it again). Returns at once. */
esp_err_t wifi_service_scan(void);
/* How the last scan went, and its networks, strongest first. */
wifi_svc_scan_t wifi_service_networks(wifi_svc_network_t out[WIFI_SVC_NETWORKS_MAX], int *count);
void wifi_service_status(wifi_svc_status_t *out);
bool wifi_service_connected(void);
/* Power save: none while a device is connected (key latency), maximum modem sleep while nobody is. */
void wifi_service_set_busy(bool busy);
const char *wifi_service_state_name(wifi_svc_state_t state);    /* "off" "connecting" "connected" "failed" */
const char *wifi_service_reason_name(wifi_svc_reason_t reason); /* "" "no_coprocessor" "init" "no_ap" ... */

#ifdef __cplusplus
}
#endif
