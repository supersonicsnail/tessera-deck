// Wi-Fi on the virtual panel (stand-in for esp/main/wifi_service.c, which needs the C5). A stored network
// "connects" at once with the address 127.0.0.1, and the link server listens on SIM_LINK_PORT, so the host
// can reach the unchanged link code over TCP. Without SIM_LINK_PORT nothing listens. SIM_WIFI=fail models a C5
// that does not answer.
#include <cstdlib>
#include <cstring>
#include <mutex>

#include "link/link_server.h"
#include "sim.h"
#include "wifi_service.h"

namespace {
std::mutex lock;
wifi_svc_status_t status;
bool busy;

void connect_now(const char *ssid) {
    std::lock_guard<std::mutex> hold(lock);
    strncpy(status.ssid, ssid, sizeof(status.ssid) - 1);
    if (getenv("SIM_WIFI") && !strcmp(getenv("SIM_WIFI"), "fail")) {
        status.state = WIFI_SVC_FAILED;
        status.reason = WIFI_REASON_NO_COPROCESSOR;
        return;
    }
    status.state = WIFI_SVC_CONNECTED;
    status.reason = WIFI_REASON_NONE;
    strcpy(status.ip, "127.0.0.1");
    status.rssi = -48;
    strcpy(status.cp_version, "2.12.9");
}

void listen_if_asked() {
    const char *port = getenv("SIM_LINK_PORT");
    if (port && atoi(port) > 0) link_server_start(static_cast<uint16_t>(atoi(port)));
}
}  // namespace

extern "C" esp_err_t wifi_service_init(void) {
    link_wifi_t stored;
    if (link_store_wifi(&stored)) {
        connect_now(stored.ssid);
        if (wifi_service_connected()) listen_if_asked();
    }
    return ESP_OK;
}

extern "C" esp_err_t wifi_service_set(const link_wifi_t *wifi) {
    if (!wifi || !wifi->ssid[0]) return ESP_ERR_INVALID_ARG;
    const esp_err_t result = link_store_set_wifi(wifi);
    if (result != ESP_OK) return result;
    sim_trace("wifi_set", "\"ssid\":\"%s\"", wifi->ssid);  // never the password
    connect_now(wifi->ssid);
    if (wifi_service_connected()) listen_if_asked();
    return ESP_OK;
}

extern "C" esp_err_t wifi_service_clear(void) {
    const esp_err_t result = link_store_clear_wifi();
    if (result != ESP_OK) return result;
    std::lock_guard<std::mutex> hold(lock);
    memset(&status, 0, sizeof(status));
    sim_trace("wifi_clear", "");
    return ESP_OK;
}

extern "C" void wifi_service_status(wifi_svc_status_t *out) {
    std::lock_guard<std::mutex> hold(lock);
    *out = status;
}

extern "C" bool wifi_service_connected(void) {
    std::lock_guard<std::mutex> hold(lock);
    return status.state == WIFI_SVC_CONNECTED;
}

extern "C" void wifi_service_set_busy(bool value) {
    std::lock_guard<std::mutex> hold(lock);
    if (busy != value) sim_trace("wifi_power_save", "\"on\":%s", value ? "false" : "true");
    busy = value;
}

extern "C" const char *wifi_service_state_name(wifi_svc_state_t state) {
    switch (state) {
    case WIFI_SVC_CONNECTING: return "connecting";
    case WIFI_SVC_CONNECTED: return "connected";
    case WIFI_SVC_FAILED: return "failed";
    default: return "off";
    }
}

extern "C" const char *wifi_service_reason_name(wifi_svc_reason_t reason) {
    static const char *const names[] = {"", "no_coprocessor", "init", "no_ap", "auth", "no_ip", "lost", "crashed", "storage"};
    return reason >= 0 && reason < static_cast<int>(sizeof(names) / sizeof(names[0])) ? names[reason] : "";
}
