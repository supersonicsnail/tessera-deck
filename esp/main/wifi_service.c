#include "wifi_service.h"

#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_hosted.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_net_stack.h"
#include "esp_netif_sntp.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "nvs.h"
#include "link/host_link.h"
#include "link/link_server.h"
#include "link/link_watchdog.h"
#include "lwip/etharp.h"
#include "lwip/netif.h"
#include "mdns.h"
#include "protocol_version.h"
#include "time_service.h"

#define BOARD_ID_TEXT "tessera-p4-ws10"
#define STR2(x) #x
#define STR(x) STR2(x)
#define PROTOCOL_TEXT STR(TESSERA_PROTOCOL)

/* Every Wi-Fi and hosted call runs on this one task; event handlers and timers only post to its queue.
 * No ESP_ERROR_CHECK anywhere: a failing C5 only makes Wi-Fi unavailable, never the panel.
 * Ported from upstream's esphome-beta (stage A); the network itself is kept by link_store.c.
 * Never log the password, the line that carried it, or a wifi_config_t. */

static const char *TAG = "tessera_wifi";
static const char *NAMESPACE = "tessera_net"; /* the boot guard only */

#define START_DELAY_MS 3000
#define INIT_TIMEOUT_US (15LL * 1000000)
#define DHCP_TIMEOUT_US (30LL * 1000000)
#define RSSI_PERIOD_US (30LL * 1000000)
#define AUTH_RETRY_MS (5 * 60 * 1000)
#define BACKOFF_CAP_MS 60000
#define GIVE_UP_AFTER 3
#define WATCH_PERIOD_US (10LL * 1000000)       /* how often the link watchdog looks */
#define PROBE_STEPS 15                         /* ARP questions to the router, 200 ms apart */
#define RECOVER_RETRY_US (5LL * 1000000)       /* the C5 did not come back: the next reset */
#define RECOVER_WAIT_US (10LL * 60 * 1000000)  /* three resets did not help, and a restart is not wanted */
#define STUCK_US (60LL * 1000000)              /* a hosted call that never returns */
#define SCAN_TIMEOUT_US (15LL * 1000000)
/* The 5 GHz access point wins unless it is this much weaker (dB) than the 2.4 GHz one of the same name. */
#define PREFER_5GHZ_DB 15

typedef enum {
    EV_SET, EV_CLEAR, EV_STA_START, EV_STA_CONNECTED, EV_STA_DISCONNECTED, EV_GOT_IP,
    EV_RETRY, EV_DHCP_TIMEOUT, EV_RSSI, EV_TRANSPORT_FAILED, EV_BUSY, EV_IDLE,
    EV_WATCH, EV_RECOVER, EV_SCAN, EV_SCAN_DONE, EV_SCAN_TIMEOUT,
} wifi_msg_type_t;

typedef struct {
    uint8_t type;
    uint16_t reason; /* wifi_err_reason_t for EV_STA_DISCONNECTED */
    uint32_t ip;     /* EV_GOT_IP, network byte order */
} wifi_msg_t;

static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static wifi_svc_status_t s_status;
static QueueHandle_t s_queue;
static volatile bool s_wanted;      /* credentials stored and not cleared since; set by the caller's thread */
static volatile bool s_bringing_up; /* the task is inside esp_hosted_init / connect / esp_wifi_init */
static esp_timer_handle_t s_init_timer, s_retry_timer, s_dhcp_timer, s_rssi_timer;
static esp_timer_handle_t s_watch_timer, s_recover_timer, s_stuck_timer, s_scan_timer;
static volatile bool s_ever_connected; /* had an address since the panel started: a restart can bring that back */
static volatile bool s_going_down;     /* the hosted stack is being taken down: its farewell events mean nothing */
static wifi_svc_scan_t s_scan;         /* these three under s_lock */
static wifi_svc_network_t s_networks[WIFI_SVC_NETWORKS_MAX];
static int s_network_count;

/* Task-only state. */
static bool s_stack_up;        /* netif, event loop, hosted and esp_wifi_init done */
static bool s_hosted_up;       /* esp_hosted_init was called and not undone */
static bool s_scan_started;    /* esp_wifi_start was only for a scan: no network is stored */
static link_watchdog_t s_watchdog;
static bool s_started;         /* esp_wifi_start called and not stopped */
static bool s_was_connected;   /* had an address since the last connect attempt began */
static bool s_busy;            /* a device is connected: no power save */
static bool s_looking;         /* a scan for the stored network's access points runs; the best one is joined after it */
static wifi_ap_record_t s_best; /* what the last look chose; primary 0 when it found nothing */
static bool s_scan_waits;      /* AD_WIFI_SCAN came meanwhile and goes first when that is done */
static bool s_announced;       /* mDNS and the link server are running */
static int64_t s_own_disconnect_us; /* when this task last called esp_wifi_disconnect or esp_wifi_stop */
static int s_auth_fails, s_no_ap_fails, s_backoff_step;

/* ---- status ---- */

static void set_state(wifi_svc_state_t state, wifi_svc_reason_t reason)
{
    bool changed;
    portENTER_CRITICAL(&s_lock);
    changed = s_status.state != state || s_status.reason != reason;
    s_status.state = state;
    s_status.reason = reason;
    if (state != WIFI_SVC_CONNECTED) {
        changed = changed || s_status.ip[0];
        s_status.ip[0] = '\0';
        s_status.rssi = 0;
        s_status.channel = 0;
    }
    portEXIT_CRITICAL(&s_lock);
    if (changed) ESP_LOGI(TAG, "Wi-Fi %s%s%s", wifi_service_state_name(state), reason ? ": " : "",
                          wifi_service_reason_name(reason));
}

static void set_ssid(const char *ssid)
{
    portENTER_CRITICAL(&s_lock);
    if (strncmp(s_status.ssid, ssid, sizeof(s_status.ssid)) != 0) {
        strlcpy(s_status.ssid, ssid, sizeof(s_status.ssid));
    }
    portEXIT_CRITICAL(&s_lock);
}

static int8_t read_rssi(void)
{
    int rssi = 0;
    if (esp_wifi_sta_get_rssi(&rssi) != ESP_OK) return 0;
    return (int8_t)(rssi < -127 ? -127 : rssi > 0 ? 0 : rssi);
}

static void set_rssi(int8_t rssi)
{
    portENTER_CRITICAL(&s_lock);
    if (s_status.state == WIFI_SVC_CONNECTED) s_status.rssi = rssi; /* not a version bump */
    portEXIT_CRITICAL(&s_lock);
}

void wifi_service_status(wifi_svc_status_t *out)
{
    if (!out) return;
    portENTER_CRITICAL(&s_lock);
    *out = s_status;
    portEXIT_CRITICAL(&s_lock);
}

bool wifi_service_connected(void)
{
    portENTER_CRITICAL(&s_lock);
    const bool connected = s_status.state == WIFI_SVC_CONNECTED;
    portEXIT_CRITICAL(&s_lock);
    return connected;
}

const char *wifi_service_state_name(wifi_svc_state_t state)
{
    switch (state) {
    case WIFI_SVC_CONNECTING: return "connecting";
    case WIFI_SVC_CONNECTED: return "connected";
    case WIFI_SVC_FAILED: return "failed";
    default: return "off";
    }
}

const char *wifi_service_reason_name(wifi_svc_reason_t reason)
{
    switch (reason) {
    case WIFI_REASON_NO_COPROCESSOR: return "no_coprocessor";
    case WIFI_REASON_INIT: return "init";
    case WIFI_REASON_NO_AP: return "no_ap";
    case WIFI_REASON_AUTH: return "auth";
    case WIFI_REASON_NO_IP: return "no_ip";
    case WIFI_REASON_LOST: return "lost";
    case WIFI_REASON_CRASHED: return "crashed";
    case WIFI_REASON_STORAGE: return "storage";
    default: return "";
    }
}

/* ---- storage ---- */

static void wipe(void *data, size_t size)
{
    volatile unsigned char *bytes = (volatile unsigned char *)data;
    while (size--) *bytes++ = 0;
}

static void guard_write(uint8_t value)
{
    nvs_handle_t handle;
    if (nvs_open(NAMESPACE, NVS_READWRITE, &handle) != ESP_OK) return;
    uint8_t current = 0;
    if (nvs_get_u8(handle, "boot_guard", &current) != ESP_OK || current != value) {
        if (nvs_set_u8(handle, "boot_guard", value) == ESP_OK) nvs_commit(handle);
    }
    nvs_close(handle);
}


/* ---- events, timers ---- */

static bool post(wifi_msg_type_t type, uint16_t reason, uint32_t ip)
{
    const wifi_msg_t msg = {.type = (uint8_t)type, .reason = reason, .ip = ip};
    return s_queue && xQueueSend(s_queue, &msg, 0) == pdTRUE;
}

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (s_going_down) return;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) post(EV_STA_START, 0, 0);
    else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_CONNECTED) post(EV_STA_CONNECTED, 0, 0);
    else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED)
        post(EV_STA_DISCONNECTED, data ? ((wifi_event_sta_disconnected_t *)data)->reason : 0, 0);
    else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP)
        post(EV_GOT_IP, 0, data ? ((ip_event_got_ip_t *)data)->ip_info.ip.addr : 0);
    else if (base == WIFI_EVENT && id == WIFI_EVENT_SCAN_DONE) post(EV_SCAN_DONE, 0, 0);
    else if (base == ESP_HOSTED_EVENT && id == ESP_HOSTED_EVENT_TRANSPORT_FAILURE) post(EV_TRANSPORT_FAILED, 0, 0);
}

static void on_timer(void *arg) { post((wifi_msg_type_t)(uintptr_t)arg, 0, 0); }

/* The task may sit inside a hosted call that never returns; this timer reports it all the same. */
static void on_init_timeout(void *arg)
{
    (void)arg;
    if (s_bringing_up && s_wanted) set_state(WIFI_SVC_FAILED, WIFI_REASON_NO_COPROCESSOR);
}

static bool may_restart(void) { return s_ever_connected && !host_link_usb_active(); }

/* A recovery that hangs inside a hosted call holds the task, so nothing but this timer can end it. */
static void on_stuck(void *arg)
{
    (void)arg;
    if (may_restart()) {
        ESP_LOGE(TAG, "The Wi-Fi chip's driver hangs; restarting the panel");
        esp_restart();
    }
    esp_timer_start_once(s_stuck_timer, (uint64_t)STUCK_US);
}

static esp_timer_handle_t make_timer(esp_timer_cb_t callback, wifi_msg_type_t type, const char *name)
{
    const esp_timer_create_args_t args = {.callback = callback, .arg = (void *)(uintptr_t)type, .name = name};
    esp_timer_handle_t timer = NULL;
    return esp_timer_create(&args, &timer) == ESP_OK ? timer : NULL;
}

static void timer_once(esp_timer_handle_t timer, int64_t delay_us)
{
    if (!timer) return;
    esp_timer_stop(timer);
    esp_timer_start_once(timer, (uint64_t)delay_us);
}

static void timer_stop(esp_timer_handle_t timer)
{
    if (timer) esp_timer_stop(timer);
}

static void stop_timers(void)
{
    timer_stop(s_retry_timer);
    timer_stop(s_dhcp_timer);
    timer_stop(s_rssi_timer);
    timer_stop(s_watch_timer);
    timer_stop(s_recover_timer);
}

/* 2, 4, 8, 16, 32, then 60 s, each +-20 %. */
static void schedule_retry(int64_t fixed_ms)
{
    int64_t delay_ms = fixed_ms;
    if (!delay_ms) {
        delay_ms = 2000LL << (s_backoff_step < 5 ? s_backoff_step : 5);
        if (delay_ms > BACKOFF_CAP_MS) delay_ms = BACKOFF_CAP_MS;
        if (s_backoff_step < 6) ++s_backoff_step;
    }
    const int64_t span = delay_ms * 2 / 5; /* 40 % wide, centred on the delay */
    delay_ms += (int64_t)(esp_random() % (uint32_t)(span + 1)) - span / 2;
    timer_once(s_retry_timer, delay_ms * 1000);
}

/* ---- bring-up ---- */

static bool crashed_last_boot(void)
{
    const esp_reset_reason_t reset = esp_reset_reason();
    return reset == ESP_RST_PANIC || reset == ESP_RST_INT_WDT || reset == ESP_RST_TASK_WDT || reset == ESP_RST_WDT;
}

static void read_identity(void)
{
    uint8_t mac[6] = {0};  /* only for the log */
    esp_hosted_coprocessor_fwver_t version;
    memset(&version, 0, sizeof(version));
    const bool have_mac = esp_wifi_get_mac(WIFI_IF_STA, mac) == ESP_OK;
    const bool have_version = esp_hosted_get_coprocessor_fwversion(&version) == 0;
    char text[16] = "";
    if (have_version)
        snprintf(text, sizeof(text), "%u.%u.%u", (unsigned)(version.major1 % 1000), (unsigned)(version.minor1 % 1000),
                 (unsigned)(version.patch1 % 1000));
    portENTER_CRITICAL(&s_lock);
    if (have_version) strlcpy(s_status.cp_version, text, sizeof(s_status.cp_version));
    portEXIT_CRITICAL(&s_lock);
    if (have_version) {
        ESP_LOGI(TAG, "C5 ESP-Hosted %s, host %d.%d", text, ESP_HOSTED_VERSION_MAJOR_1, ESP_HOSTED_VERSION_MINOR_1);
        if (version.major1 != ESP_HOSTED_VERSION_MAJOR_1 || version.minor1 != ESP_HOSTED_VERSION_MINOR_1)
            ESP_LOGW(TAG, "C5 firmware %s does not match the host's ESP-Hosted %d.%d", text, ESP_HOSTED_VERSION_MAJOR_1,
                     ESP_HOSTED_VERSION_MINOR_1);
    }
    if (have_mac) ESP_LOGI(TAG, "Wi-Fi MAC %02x:%02x:%02x:%02x:%02x:%02x", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    /* The name the laptop looks for (docs/WIFI.md): DHCP and mDNS agree on it. */
    esp_netif_t *netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (netif) esp_netif_set_hostname(netif, "tessera");
}

static void own_disconnect(bool stop)
{
    s_own_disconnect_us = esp_timer_get_time();
    if (stop) esp_wifi_stop();
    else esp_wifi_disconnect();
}

/* Undoes the hosted stack, dead or alive. esp_hosted_init after it pulls the C5's reset line (GPIO54) again. */
static void hosted_down(void)
{
    s_going_down = true;
    if (s_hosted_up) esp_hosted_deinit();
    s_hosted_up = s_stack_up = s_started = s_was_connected = s_scan_started = s_looking = s_scan_waits = false;
    vTaskDelay(pdMS_TO_TICKS(100)); /* its disconnect and stop events */
    s_going_down = false;
}

/* Netif, event loop, the C5 and esp_wifi_init. Sets FAILED and returns false when any of it fails. */
static bool bring_up(void)
{
    if (s_stack_up) return true;
    ESP_LOGI(TAG, "Starting Wi-Fi; DMA heap free %u", (unsigned)heap_caps_get_free_size(MALLOC_CAP_DMA));
    static bool netif_ready = false;
    if (!netif_ready) {
        esp_err_t result = esp_netif_init();
        if (result == ESP_OK) {
            result = esp_event_loop_create_default();
            if (result == ESP_ERR_INVALID_STATE) result = ESP_OK;
        }
        if (result == ESP_OK && !esp_netif_create_default_wifi_sta()) result = ESP_FAIL;
        if (result == ESP_OK) {
            esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL);
            esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL);
            esp_event_handler_register(ESP_HOSTED_EVENT, ESP_HOSTED_EVENT_TRANSPORT_FAILURE, on_event, NULL);
        }
        if (result != ESP_OK) {
            ESP_LOGW(TAG, "Network setup failed: %s", esp_err_to_name(result));
            set_state(WIFI_SVC_FAILED, WIFI_REASON_INIT);
            return false;
        }
        netif_ready = true;
    }
    /* A crash from here to esp_wifi_init turns Wi-Fi off on the next boot (see crashed_last_boot). */
    if (!s_ever_connected) guard_write(1); /* later a crash restarts the panel, and that start is guarded */
    s_bringing_up = true;
    timer_once(s_init_timer, INIT_TIMEOUT_US);
    s_hosted_up = true;
    bool up = esp_hosted_init() == 0 && esp_hosted_connect_to_slave() == 0;
    const wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    const esp_err_t result = up ? esp_wifi_init(&init) : ESP_FAIL;
    up = up && result == ESP_OK;
    timer_stop(s_init_timer);
    s_bringing_up = false;
    if (!s_ever_connected) guard_write(0);
    if (!up) {
        ESP_LOGW(TAG, "The Wi-Fi chip did not answer (%s)", esp_err_to_name(result));
        hosted_down(); /* or the next esp_hosted_init only repeats this answer */
        set_state(WIFI_SVC_FAILED, WIFI_REASON_NO_COPROCESSOR);
        return false;
    }
    s_stack_up = true;
    wifi_svc_status_t now;
    wifi_service_status(&now);
    /* A C5 slower than INIT_TIMEOUT_US: the init timer already reported it missing. */
    if (s_wanted && now.state == WIFI_SVC_FAILED && now.reason == WIFI_REASON_NO_COPROCESSOR)
        set_state(WIFI_SVC_CONNECTING, WIFI_REASON_NONE);
    read_identity();
    ESP_LOGI(TAG, "Wi-Fi chip ready; DMA heap free %u, stack left %u",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_DMA), (unsigned)uxTaskGetStackHighWaterMark(NULL));
    return true;
}

/* Loads the stored credentials into the C5 (RAM only), for one access point when `ap` is given. */
static esp_err_t load_config(const wifi_ap_record_t *ap)
{
    link_wifi_t credentials;
    if (!link_store_wifi(&credentials)) return ESP_ERR_NOT_FOUND;
    wifi_config_t config;
    memset(&config, 0, sizeof(config));
    memcpy(config.sta.ssid, credentials.ssid, strlen(credentials.ssid));
    memcpy(config.sta.password, credentials.password, strlen(credentials.password));
    config.sta.threshold.authmode = credentials.password[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    config.sta.pmf_cfg.capable = true;
    wipe(&credentials, sizeof(credentials));
    if (ap) {
        config.sta.bssid_set = true;
        memcpy(config.sta.bssid, ap->bssid, sizeof(config.sta.bssid));
        config.sta.channel = ap->primary;
        config.sta.scan_method = WIFI_FAST_SCAN;
    } else { /* nothing found (a hidden name, a failed scan): the chip looks for itself */
        config.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
        config.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;
        config.sta.threshold.rssi_5g_adjustment = PREFER_5GHZ_DB;
    }
    const esp_err_t result = esp_wifi_set_config(WIFI_IF_STA, &config);
    wipe(&config, sizeof(config));
    return result;
}

static void recover(const char *why);

static void join(const wifi_ap_record_t *ap)
{
    load_config(ap);
    if (esp_wifi_connect() == ESP_FAIL) recover("the chip does not answer"); /* an RPC without a reply */
}

/* Joining starts with a look at every channel, and look_done picks the access point. Left to itself the C5's firmware
 * (2.12.9) took the 2.4 GHz one about every other time, also when 5 GHz was 6 dB stronger (measured 23 Dec 2026). */
static void look_and_join(void)
{
    link_wifi_t credentials;
    if (!link_store_wifi(&credentials)) {
        set_state(WIFI_SVC_FAILED, WIFI_REASON_STORAGE);
        return;
    }
    wipe(credentials.password, sizeof(credentials.password));
    const wifi_scan_config_t config = {
        .ssid = (uint8_t *)credentials.ssid,
        .scan_type = WIFI_SCAN_TYPE_ACTIVE,
        /* Most 5 GHz channels are only listened on. 120 ms, little more than one beacon (102 ms), missed the access
         * point in 3 looks of 5; this hears at least two. */
        .scan_time = {.active = {.min = 40, .max = 80}, .passive = 250},
    };
    s_looking = esp_wifi_scan_start(&config, false) == ESP_OK;
    if (s_looking) timer_once(s_scan_timer, SCAN_TIMEOUT_US);
    else join(NULL);
}

/* Whether an access point's protection fits the stored network. Another one with the same name must not be chosen:
 * joining it would fail, however strong it is. */
static bool fits(wifi_auth_mode_t mode, bool password)
{
    if (!password) return mode == WIFI_AUTH_OPEN;
    return mode == WIFI_AUTH_WPA2_PSK || mode == WIFI_AUTH_WPA_WPA2_PSK || mode == WIFI_AUTH_WPA3_PSK ||
           mode == WIFI_AUTH_WPA2_WPA3_PSK;
}

static void scan_begin(void);

static void look_done(void)
{
    s_looking = false;
    timer_stop(s_scan_timer);
    uint16_t total = 0;
    if (esp_wifi_scan_get_ap_num(&total) != ESP_OK) total = 0;
    if (total > 32) total = 32;
    wifi_ap_record_t *records = total ? heap_caps_calloc(total, sizeof(*records), MALLOC_CAP_SPIRAM) : NULL;
    if (!records || esp_wifi_scan_get_ap_records(&total, records) != ESP_OK) {
        esp_wifi_clear_ap_list();
        total = 0;
    }
    memset(&s_best, 0, sizeof(s_best));
    int best_score = 0;
    link_wifi_t credentials;
    const bool password = link_store_wifi(&credentials) && credentials.password[0];
    wipe(&credentials, sizeof(credentials));
    for (int i = 0; i < total; ++i) {
        if (!fits(records[i].authmode, password)) continue;
        const int score = records[i].rssi + (records[i].primary > 14 ? PREFER_5GHZ_DB : 0);
        ESP_LOGI(TAG, "Found it on channel %u, %d dBm", records[i].primary, records[i].rssi);
        if (!s_best.primary || score > best_score) {
            s_best = records[i];
            best_score = score;
        }
    }
    if (s_scan_waits) {
        s_scan_waits = false;
        scan_begin(); /* scan_end tries to join again */
    } else {
        join(s_best.primary ? &s_best : NULL);
    }
    heap_caps_free(records);
}

/* Starts or reconnects with the stored credentials. */
static void apply_and_connect(void)
{
    link_wifi_t credentials;
    if (!link_store_wifi(&credentials)) {
        set_state(WIFI_SVC_FAILED, WIFI_REASON_STORAGE);
        return;
    }
    set_ssid(credentials.ssid);
    wipe(&credentials, sizeof(credentials));
    if (!bring_up()) {
        timer_once(s_recover_timer, RECOVER_RETRY_US);
        return;
    }
    if (s_started) own_disconnect(false);
    esp_err_t result = esp_wifi_set_storage(WIFI_STORAGE_RAM);
    if (result == ESP_OK) result = esp_wifi_set_mode(WIFI_MODE_STA);
    if (result == ESP_OK) result = load_config(NULL);
    if (result == ESP_OK) esp_wifi_set_ps(s_busy ? WIFI_PS_NONE : WIFI_PS_MAX_MODEM);
    if (result == ESP_OK && !s_started) {
        result = esp_wifi_start(); /* joins on WIFI_EVENT_STA_START */
        s_started = result == ESP_OK;
    } else if (result == ESP_OK) {
        look_and_join();
    }
    if (result != ESP_OK) {
        ESP_LOGW(TAG, "Wi-Fi start failed: %s", esp_err_to_name(result));
        set_state(WIFI_SVC_FAILED, WIFI_REASON_INIT);
        if (result == ESP_FAIL) { /* a command without a reply: the chip hangs. Other errors are about the settings */
            hosted_down();
            timer_once(s_recover_timer, RECOVER_RETRY_US);
        }
    }
}

/* ---- the link watchdog ---- */

static void recover(const char *why)
{
    ESP_LOGW(TAG, "Wi-Fi is dead: %s", why);
    stop_timers();
    const link_watchdog_action_t action = link_watchdog_dead(&s_watchdog, esp_timer_get_time(), may_restart());
    if (action == LINK_WATCHDOG_RESTART) {
        ESP_LOGE(TAG, "%d resets of the Wi-Fi chip did not help; restarting the panel", LINK_WATCHDOG_RESETS);
        vTaskDelay(pdMS_TO_TICKS(100)); /* the log line */
        esp_restart();
    }
    timer_once(s_stuck_timer, STUCK_US);
    hosted_down();
    if (action == LINK_WATCHDOG_WAIT) {
        ESP_LOGW(TAG, "Trying the Wi-Fi chip again in %d minutes", (int)(RECOVER_WAIT_US / 60000000));
        set_state(WIFI_SVC_FAILED, WIFI_REASON_NO_COPROCESSOR);
        timer_once(s_recover_timer, RECOVER_WAIT_US);
    } else {
        ESP_LOGW(TAG, "Resetting the Wi-Fi chip");
        set_state(WIFI_SVC_CONNECTING, WIFI_REASON_LOST);
        apply_and_connect();
    }
    timer_stop(s_stuck_timer);
}

typedef struct {
    esp_netif_t *netif;
    ip4_addr_t router;
    bool first, answered;
} probe_t;

/* On the TCP/IP task. The router's address is forgotten first, so only a fresh answer counts. */
static esp_err_t probe_step(void *arg)
{
    probe_t *probe = (probe_t *)arg;
    struct netif *netif = (struct netif *)esp_netif_get_netif_impl(probe->netif);
    if (!netif) return ESP_FAIL;
    struct eth_addr *mac;
    const ip4_addr_t *ip;
    if (probe->first) etharp_cleanup_netif(netif);
    probe->answered = !probe->first && etharp_find_addr(netif, &probe->router, &mac, &ip) >= 0;
    if (!probe->answered) etharp_request(netif, &probe->router);
    probe->first = false;
    return ESP_OK;
}

/* Whether the router answers ARP, which every router does (unlike ping). True when there is nobody to ask. */
static bool router_answers(void)
{
    probe_t probe = {.netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF"), .first = true};
    esp_netif_ip_info_t address;
    if (!probe.netif || esp_netif_get_ip_info(probe.netif, &address) != ESP_OK || !address.gw.addr) return true;
    probe.router.addr = address.gw.addr;
    for (int step = 0; step <= PROBE_STEPS && !probe.answered; ++step) {
        if (step) vTaskDelay(pdMS_TO_TICKS(200));
        if (esp_netif_tcpip_exec(probe_step, &probe) != ESP_OK) return true;
    }
    return probe.answered;
}

/* Every 10 s while connected. Devices that are gone (a sleeping laptop) and a dead C5 look the same from here, so
 * after 30 quiet seconds the router decides. Costs one ARP packet every 30 s while no device is connected. */
static void watch_link(void)
{
    if (!wifi_service_connected() || s_scan == WIFI_SCAN_RUNNING) return;
    if (!link_store_has_role(LINK_ROLE_PC) && !link_store_has_role(LINK_ROLE_SERVER)) return;
    const int64_t heard = host_link_last_heard();
    if (heard > s_watchdog.alive_us) link_watchdog_alive(&s_watchdog, heard);
    if (!link_watchdog_silent(&s_watchdog, esp_timer_get_time())) return;
    timer_once(s_stuck_timer, STUCK_US);
    const bool alive = router_answers();
    timer_stop(s_stuck_timer);
    if (alive) link_watchdog_alive(&s_watchdog, esp_timer_get_time());
    else if (wifi_service_connected()) recover("no device for 30 s, and the router does not answer");
}

/* ---- looking for networks ---- */

static void set_scan(wifi_svc_scan_t state)
{
    portENTER_CRITICAL(&s_lock);
    s_scan = state;
    portEXIT_CRITICAL(&s_lock);
}

static void scan_end(wifi_svc_scan_t state)
{
    timer_stop(s_scan_timer);
    set_scan(state);
    if (s_scan_started) { /* no network is stored: the radio goes off again */
        s_scan_started = false;
        if (!s_wanted) {
            own_disconnect(true);
            s_started = false;
        }
    }
    if (!s_wanted) set_state(WIFI_SVC_OFF, WIFI_REASON_NONE);
    else if (s_started && !wifi_service_connected()) schedule_retry(1000); /* it was still joining */
}

static void scan_begin(void)
{
    if (!bring_up()) {
        scan_end(WIFI_SCAN_FAILED);
        if (s_wanted) timer_once(s_recover_timer, RECOVER_RETRY_US);
        return;
    }
    esp_err_t result = ESP_OK;
    if (!s_started) {
        esp_wifi_set_storage(WIFI_STORAGE_RAM);
        result = esp_wifi_set_mode(WIFI_MODE_STA);
        if (result == ESP_OK) result = esp_wifi_start();
        s_started = s_scan_started = result == ESP_OK;
    } else if (!wifi_service_connected()) {
        timer_stop(s_retry_timer);
        own_disconnect(false); /* it cannot look around while it joins */
    }
    const wifi_scan_config_t config = {
        .scan_type = WIFI_SCAN_TYPE_ACTIVE,
        .scan_time = {.active = {.min = 40, .max = 80}, .passive = 120},
    };
    if (result == ESP_OK) result = esp_wifi_scan_start(&config, false);
    if (result != ESP_OK) {
        ESP_LOGW(TAG, "Looking for networks failed: %s", esp_err_to_name(result));
        scan_end(WIFI_SCAN_FAILED);
        return;
    }
    timer_once(s_scan_timer, SCAN_TIMEOUT_US);
}

/* One entry per name, strongest first. Hidden networks have no name to show. */
static void add_network(wifi_svc_network_t *list, int *count, const wifi_ap_record_t *record)
{
    if (!record->ssid[0]) return;
    wifi_svc_network_t network = {.rssi = record->rssi, .locked = record->authmode != WIFI_AUTH_OPEN,
                                  .ghz5 = record->primary > 14};
    strlcpy(network.ssid, (const char *)record->ssid, sizeof(network.ssid));
    for (int i = 0; i < *count; ++i) {
        if (strcmp(list[i].ssid, network.ssid) != 0) continue;
        network.ghz5 |= list[i].ghz5;
        if (list[i].rssi >= network.rssi) {
            list[i].ghz5 = network.ghz5;
            return;
        }
        memmove(list + i, list + i + 1, (size_t)(--*count - i) * sizeof(*list));
        break;
    }
    int at = *count;
    while (at && list[at - 1].rssi < network.rssi) --at;
    if (at >= WIFI_SVC_NETWORKS_MAX) return;
    if (*count == WIFI_SVC_NETWORKS_MAX) --*count;
    memmove(list + at + 1, list + at, (size_t)(*count - at) * sizeof(*list));
    list[at] = network;
    ++*count;
}

static void scan_done(void)
{
    static wifi_svc_network_t found[WIFI_SVC_NETWORKS_MAX];
    uint16_t total = 0;
    int count = 0;
    esp_err_t result = esp_wifi_scan_get_ap_num(&total);
    if (total > 64) total = 64;
    wifi_ap_record_t *records = NULL;
    if (result == ESP_OK && total) {
        records = heap_caps_calloc(total, sizeof(*records), MALLOC_CAP_SPIRAM);
        result = records ? esp_wifi_scan_get_ap_records(&total, records) : ESP_ERR_NO_MEM;
    }
    if (result == ESP_OK) {
        for (int i = 0; i < total; ++i) add_network(found, &count, &records[i]);
        portENTER_CRITICAL(&s_lock);
        memcpy(s_networks, found, sizeof(s_networks));
        s_network_count = count;
        portEXIT_CRITICAL(&s_lock);
    } else {
        esp_wifi_clear_ap_list();
    }
    heap_caps_free(records);
    scan_end(result == ESP_OK ? WIFI_SCAN_DONE : WIFI_SCAN_FAILED);
}

/* tessera.local, _tessera._tcp on the link port, then the server itself. */
static void announce(void)
{
    if (mdns_init() == ESP_OK) {
        mdns_hostname_set("tessera");
        mdns_instance_name_set("Tessera panel");
        mdns_txt_item_t txt[] = {{"board", BOARD_ID_TEXT}, {"protocol", PROTOCOL_TEXT}};
        mdns_service_add(NULL, "_tessera", "_tcp", LINK_PORT, txt, sizeof(txt) / sizeof(txt[0]));
    } else {
        ESP_LOGW(TAG, "mDNS did not start: the laptop can still connect by address");
    }
    link_server_start(LINK_PORT);
    s_announced = true;
}

/* ---- the task ---- */

static bool is_auth_reason(uint16_t reason)
{
    return reason == WIFI_REASON_AUTH_FAIL || reason == WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT ||
           reason == WIFI_REASON_HANDSHAKE_TIMEOUT || reason == WIFI_REASON_AUTH_EXPIRE ||
           reason == WIFI_REASON_ASSOC_FAIL || reason == WIFI_REASON_MIC_FAILURE;
}

static bool is_no_ap_reason(uint16_t reason)
{
    return reason == WIFI_REASON_NO_AP_FOUND || reason == WIFI_REASON_NO_AP_FOUND_W_COMPATIBLE_SECURITY ||
           reason == WIFI_REASON_NO_AP_FOUND_IN_AUTHMODE_THRESHOLD ||
           reason == WIFI_REASON_NO_AP_FOUND_IN_RSSI_THRESHOLD;
}

static void on_disconnected(uint16_t reason)
{
    timer_stop(s_dhcp_timer);
    timer_stop(s_rssi_timer);
    timer_stop(s_watch_timer);
    /* Our own disconnect (new settings, the DHCP timeout, AD_WIFI_CLEAR): whoever called it goes on. */
    if (reason == WIFI_REASON_ASSOC_LEAVE && esp_timer_get_time() - s_own_disconnect_us < 5LL * 1000000) return;
    ESP_LOGI(TAG, "Disconnected (reason %u)", (unsigned)reason);
    wifi_svc_status_t now;
    wifi_service_status(&now);
    if (is_auth_reason(reason)) {
        s_no_ap_fails = 0;
        if (++s_auth_fails >= GIVE_UP_AFTER) {
            s_auth_fails = GIVE_UP_AFTER;
            set_state(WIFI_SVC_FAILED, WIFI_REASON_AUTH);
            schedule_retry(AUTH_RETRY_MS); /* a router may block a client that keeps guessing */
            return;
        }
    } else if (is_no_ap_reason(reason)) {
        s_auth_fails = 0;
        if (++s_no_ap_fails >= GIVE_UP_AFTER) {
            s_no_ap_fails = GIVE_UP_AFTER;
            set_state(WIFI_SVC_FAILED, WIFI_REASON_NO_AP);
            schedule_retry(BACKOFF_CAP_MS);
            return;
        }
    } else {
        s_auth_fails = s_no_ap_fails = 0;
    }
    if (s_was_connected) set_state(WIFI_SVC_CONNECTING, WIFI_REASON_LOST);
    else if (now.state != WIFI_SVC_FAILED) set_state(WIFI_SVC_CONNECTING, now.reason);
    schedule_retry(0);
}

/* The network clock (docs/WIFI.md, presence): started once Wi-Fi is up and a computer has told the panel its zone,
 * since SNTP sets real UTC. It then keeps the away clock right without a computer. pool.ntp.org, or the router's
 * server when DHCP offers one. */
static bool s_sntp_started;
static void on_network_time(struct timeval *tv)
{
    (void)tv;
    time_service_network_synced();
}
static void start_network_time(void)
{
    if (s_sntp_started || !time_service_zone_known()) return;
    esp_sntp_config_t config = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
    config.sync_cb = on_network_time;
    if (esp_netif_sntp_init(&config) == ESP_OK) {
        s_sntp_started = true;
        ESP_LOGI(TAG, "Network time: asking pool.ntp.org");
    }
}

static void on_got_ip(uint32_t address)
{
    timer_stop(s_dhcp_timer);
    timer_stop(s_retry_timer);
    s_was_connected = s_ever_connected = true;
    link_watchdog_arm(&s_watchdog, esp_timer_get_time());
    s_auth_fails = s_no_ap_fails = s_backoff_step = 0;
    char ip[16];
    const uint8_t *octet = (const uint8_t *)&address;
    snprintf(ip, sizeof(ip), "%u.%u.%u.%u", octet[0], octet[1], octet[2], octet[3]);
    const int8_t rssi = read_rssi();
    wifi_ap_record_t ap;
    const uint8_t channel = esp_wifi_sta_get_ap_info(&ap) == ESP_OK ? ap.primary : 0;
    portENTER_CRITICAL(&s_lock);
    const bool changed = s_status.state != WIFI_SVC_CONNECTED || s_status.reason != WIFI_REASON_NONE ||
                         strcmp(s_status.ip, ip) != 0;
    s_status.state = WIFI_SVC_CONNECTED;
    s_status.reason = WIFI_REASON_NONE;
    strlcpy(s_status.ip, ip, sizeof(s_status.ip));
    s_status.rssi = rssi;
    s_status.channel = channel;
    portEXIT_CRITICAL(&s_lock);
    ESP_LOGI(TAG, "Wi-Fi connected: %s, %d dBm, channel %u", ip, rssi, channel);
    if (s_watch_timer) {
        esp_timer_stop(s_watch_timer);
        esp_timer_start_periodic(s_watch_timer, WATCH_PERIOD_US);
    }
    if (s_rssi_timer) {
        esp_timer_stop(s_rssi_timer);
        esp_timer_start_periodic(s_rssi_timer, RSSI_PERIOD_US);
    }
    if (!s_announced) announce();
}

static void handle(const wifi_msg_t *msg)
{
    if (msg->type == EV_CLEAR) {
        stop_timers();
        if (s_looking) {
            s_looking = false;
            esp_wifi_scan_stop();
        }
        if (s_scan_waits) {
            s_scan_waits = false;
            set_scan(WIFI_SCAN_FAILED);
        }
        if (s_started && !s_wanted) {
            own_disconnect(true); /* the stack stays initialized: a deinit/init cycle over hosted is not trusted */
            s_started = false;
        }
        if (!s_wanted) set_state(WIFI_SVC_OFF, WIFI_REASON_NONE);
        return;
    }
    if (msg->type == EV_BUSY || msg->type == EV_IDLE) {
        s_busy = msg->type == EV_BUSY;
        if (s_started) esp_wifi_set_ps(s_busy ? WIFI_PS_NONE : WIFI_PS_MAX_MODEM);
        return;
    }
    if (msg->type == EV_SET) {
        stop_timers();
        s_auth_fails = s_no_ap_fails = s_backoff_step = 0;
        s_was_connected = false;
        s_best.primary = 0;
        if (s_wanted && s_scan == WIFI_SCAN_RUNNING) { /* the new network does not wait for the look around */
            timer_stop(s_scan_timer);
            if (s_stack_up) esp_wifi_scan_stop();
            set_scan(WIFI_SCAN_FAILED);
        }
        s_scan_started = s_scan_waits = false;
        if (s_looking) { /* for the network before */
            s_looking = false;
            esp_wifi_scan_stop();
        }
        if (s_wanted) apply_and_connect();
        return;
    }
    if (msg->type == EV_SCAN) {
        if (s_looking) s_scan_waits = true;
        else scan_begin();
        return;
    }
    if (s_looking && s_stack_up && (msg->type == EV_SCAN_DONE || msg->type == EV_SCAN_TIMEOUT)) {
        if (msg->type == EV_SCAN_TIMEOUT) esp_wifi_scan_stop();
        look_done(); /* with nothing found the chip gets a try on its own */
        return;
    }
    if (msg->type == EV_SCAN_DONE || msg->type == EV_SCAN_TIMEOUT) {
        if (s_scan != WIFI_SCAN_RUNNING || !s_stack_up) return; /* a late one, or joining's own look around */
        if (msg->type == EV_SCAN_DONE) scan_done();
        else scan_end(WIFI_SCAN_FAILED);
        return;
    }
    if (msg->type == EV_TRANSPORT_FAILED) {
        if (!s_stack_up) return; /* one failure posts several of these */
        if (s_scan == WIFI_SCAN_RUNNING) set_scan(WIFI_SCAN_FAILED);
        if (s_wanted) recover("the link to the chip failed");
        else hosted_down(); /* the next network or scan starts it afresh */
        return;
    }
    if (msg->type == EV_RECOVER) {
        if (s_wanted && !s_stack_up) recover("the chip did not come back");
        return;
    }
    if (!s_wanted || !s_started) return; /* left over from before AD_WIFI_CLEAR */
    switch (msg->type) {
    case EV_STA_START:
    case EV_RETRY:
        if (wifi_service_connected()) break;
        if (s_scan == WIFI_SCAN_RUNNING || s_looking) break; /* scan_end tries again; look_done joins */
        s_was_connected = false;
        /* A router that still holds the session from before a restart refuses once: ask the same one again. */
        if (s_auth_fails == 1 && s_best.primary) join(&s_best);
        /* Refused again: the chip chooses, so one bad access point with this name cannot keep the panel away. */
        else if (s_auth_fails > 1) join(NULL);
        else look_and_join();
        break;
    case EV_STA_CONNECTED:
        timer_once(s_dhcp_timer, DHCP_TIMEOUT_US);
        break;
    case EV_STA_DISCONNECTED:
        on_disconnected(msg->reason);
        break;
    case EV_GOT_IP:
        on_got_ip(msg->ip);
        start_network_time();
        break;
    case EV_DHCP_TIMEOUT:
        set_state(WIFI_SVC_FAILED, WIFI_REASON_NO_IP);
        own_disconnect(false);
        schedule_retry(0);
        break;
    case EV_RSSI:
        if (wifi_service_connected()) {
            set_rssi(read_rssi());
            start_network_time();  /* the zone may have come from a computer since the network came up */
        }
        break;
    case EV_WATCH:
        watch_link();
        break;
    default:
        break;
    }
}

static void wifi_task(void *arg)
{
    (void)arg;
    const int64_t uptime_ms = esp_timer_get_time() / 1000;
    if (uptime_ms < START_DELAY_MS) vTaskDelay(pdMS_TO_TICKS(START_DELAY_MS - uptime_ms));
    if (s_wanted) {
        nvs_handle_t handle;
        uint8_t guard = 0;
        if (nvs_open(NAMESPACE, NVS_READONLY, &handle) == ESP_OK) {
            nvs_get_u8(handle, "boot_guard", &guard);
            nvs_close(handle);
        }
        if (guard == 1 && crashed_last_boot()) {
            ESP_LOGW(TAG, "The last Wi-Fi start crashed the panel; Wi-Fi stays off until new settings");
            guard_write(0);
            set_state(WIFI_SVC_FAILED, WIFI_REASON_CRASHED);
        } else {
            post(EV_SET, 0, 0);
        }
    }
    for (;;) {
        wifi_msg_t msg;
        if (xQueueReceive(s_queue, &msg, portMAX_DELAY) == pdTRUE) handle(&msg);
    }
}

/* ---- public ---- */

esp_err_t wifi_service_init(void)
{
    if (s_queue) return ESP_OK;
    s_queue = xQueueCreate(16, sizeof(wifi_msg_t));
    if (!s_queue) return ESP_ERR_NO_MEM;
    s_init_timer = make_timer(on_init_timeout, EV_RETRY, "wifi_init");
    s_retry_timer = make_timer(on_timer, EV_RETRY, "wifi_retry");
    s_dhcp_timer = make_timer(on_timer, EV_DHCP_TIMEOUT, "wifi_dhcp");
    s_rssi_timer = make_timer(on_timer, EV_RSSI, "wifi_rssi");
    s_watch_timer = make_timer(on_timer, EV_WATCH, "wifi_watch");
    s_recover_timer = make_timer(on_timer, EV_RECOVER, "wifi_recover");
    s_stuck_timer = make_timer(on_stuck, EV_RECOVER, "wifi_stuck");
    s_scan_timer = make_timer(on_timer, EV_SCAN_TIMEOUT, "wifi_scan");

    link_wifi_t stored;
    s_wanted = link_store_wifi(&stored);
    const char *ssid = stored.ssid;
    if (s_wanted) {
        strlcpy(s_status.ssid, ssid, sizeof(s_status.ssid));
        s_status.state = WIFI_SVC_CONNECTING;
        ESP_LOGI(TAG, "Wi-Fi network \"%s\" stored; starting in %d s", ssid, START_DELAY_MS / 1000);
    }
    wipe(&stored, sizeof(stored));
    /* Internal stack (the default for xTaskCreate): hosted and flash calls must not run on PSRAM stacks. */
    if (xTaskCreatePinnedToCore(wifi_task, "tessera_wifi", 5120, NULL, 2, NULL, 1) != pdPASS) {
        ESP_LOGW(TAG, "Wi-Fi task not started");
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

esp_err_t wifi_service_set(const link_wifi_t *wifi)
{
    if (!wifi || !wifi->ssid[0] || !s_queue) return ESP_ERR_INVALID_ARG;
    const esp_err_t result = link_store_set_wifi(wifi);
    if (result != ESP_OK) {
        ESP_LOGW(TAG, "Wi-Fi settings not saved: %s", esp_err_to_name(result));
        return result;
    }
    s_wanted = true;
    set_ssid(wifi->ssid);
    set_state(WIFI_SVC_CONNECTING, WIFI_REASON_NONE);
    post(EV_SET, 0, 0);
    return ESP_OK;
}

esp_err_t wifi_service_clear(void)
{
    if (!s_queue) return ESP_ERR_INVALID_STATE;
    esp_err_t result = link_store_clear_wifi();
    nvs_handle_t handle;
    if (result == ESP_OK && nvs_open(NAMESPACE, NVS_READWRITE, &handle) == ESP_OK) {
        if (nvs_erase_key(handle, "boot_guard") == ESP_OK) nvs_commit(handle);
        nvs_close(handle);
    }
    if (result != ESP_OK) {
        ESP_LOGW(TAG, "Wi-Fi settings not erased: %s", esp_err_to_name(result));
        return result;
    }
    s_wanted = false;
    set_ssid("");
    set_state(WIFI_SVC_OFF, WIFI_REASON_NONE);
    post(EV_CLEAR, 0, 0);
    return ESP_OK;
}

esp_err_t wifi_service_scan(void)
{
    if (!s_queue) return ESP_ERR_INVALID_STATE;
    portENTER_CRITICAL(&s_lock);
    const bool running = s_scan == WIFI_SCAN_RUNNING;
    s_scan = WIFI_SCAN_RUNNING;
    if (!running) s_network_count = 0;
    portEXIT_CRITICAL(&s_lock);
    if (running || post(EV_SCAN, 0, 0)) return ESP_OK;
    portENTER_CRITICAL(&s_lock);
    s_scan = WIFI_SCAN_FAILED;
    portEXIT_CRITICAL(&s_lock);
    return ESP_FAIL;
}

wifi_svc_scan_t wifi_service_networks(wifi_svc_network_t out[WIFI_SVC_NETWORKS_MAX], int *count)
{
    portENTER_CRITICAL(&s_lock);
    const wifi_svc_scan_t state = s_scan;
    *count = state == WIFI_SCAN_DONE ? s_network_count : 0;
    memcpy(out, s_networks, (size_t)*count * sizeof(*out));
    portEXIT_CRITICAL(&s_lock);
    return state;
}

void wifi_service_set_busy(bool busy) { post(busy ? EV_BUSY : EV_IDLE, 0, 0); }
