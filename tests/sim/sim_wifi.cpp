// Wi-Fi on the virtual panel (stand-in for esp/main/wifi_service.c, which needs the C5). A stored network
// "connects" at once with the address 127.0.0.1, and the link server listens on SIM_LINK_PORT, so the host
// can reach the unchanged link code over TCP. Without SIM_LINK_PORT nothing listens. SIM_WIFI=fail models a C5
// that does not answer. A connected panel runs the firmware's link watchdog: the fault "wifi_dead" makes the router
// silent, and each reset of the C5 (traced as "c5_reset") uses up one count of it. AD_WIFI_SCAN finds three networks.
#include <cstdlib>
#include <cstring>
#include <mutex>

#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "link/host_link.h"
#include "link/link_server.h"
#include "link/link_watchdog.h"
#include "sim.h"
#include "sim_internal.h"
#include "wifi_service.h"

namespace {
std::mutex lock;
wifi_svc_status_t status;
bool busy;
link_watchdog_t watchdog;
int64_t scan_ready_us;  // 0: no scan yet

// As watch_link and recover in wifi_service.c, with the faults in place of the router and the chip.
void watch(void *) {
    bool dead = false;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        if (!wifi_service_connected() || !(link_store_has_role(LINK_ROLE_PC) || link_store_has_role(LINK_ROLE_SERVER))) continue;
        const int64_t now = esp_timer_get_time(), heard = host_link_last_heard();
        if (heard > watchdog.alive_us) link_watchdog_alive(&watchdog, heard);
        if (!link_watchdog_silent(&watchdog, now)) continue;
        dead = sim_fault("wifi_dead");
        if (!dead) {
            sim_trace("router_answers", "");
            link_watchdog_alive(&watchdog, now);
            continue;
        }
        switch (link_watchdog_dead(&watchdog, now, !host_link_usb_active())) {
        case LINK_WATCHDOG_RESET: sim_trace("c5_reset", "\"n\":%d", watchdog.resets); break;
        case LINK_WATCHDOG_RESTART: sim_trace("wifi_restart", ""); esp_restart(); break;
        case LINK_WATCHDOG_WAIT: sim_trace("wifi_wait", ""); break;
        }
        link_watchdog_arm(&watchdog, now);
    }
}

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
    status.channel = 36;
    link_watchdog_arm(&watchdog, esp_timer_get_time());
    static bool watching = false;
    if (!watching) watching = xTaskCreatePinnedToCore(watch, "sim_wifi", 4096, nullptr, 2, nullptr, 1) == pdPASS;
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

extern "C" esp_err_t wifi_service_scan(void) {
    std::lock_guard<std::mutex> hold(lock);
    if (!scan_ready_us || esp_timer_get_time() >= scan_ready_us) scan_ready_us = esp_timer_get_time() + 1000000;
    sim_trace("wifi_scan", "");
    return ESP_OK;
}

extern "C" wifi_svc_scan_t wifi_service_networks(wifi_svc_network_t out[WIFI_SVC_NETWORKS_MAX], int *count) {
    std::lock_guard<std::mutex> hold(lock);
    *count = 0;
    if (!scan_ready_us) return WIFI_SCAN_IDLE;
    if (esp_timer_get_time() < scan_ready_us) return WIFI_SCAN_RUNNING;
    if (getenv("SIM_WIFI") && !strcmp(getenv("SIM_WIFI"), "fail")) return WIFI_SCAN_FAILED;
    const wifi_svc_network_t found[] = {{"Home", -48, true, true}, {"Caf\xC3\xA9 \"Guest\"", -67, false, false}, {"Neighbour", -84, true, false}};
    for (const auto &network : found) out[(*count)++] = network;
    return WIFI_SCAN_DONE;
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
