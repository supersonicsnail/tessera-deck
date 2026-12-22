#include "link_commands.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

#include "link/host_link.h"
#include "link/link_server.h"
#include "link/link_store.h"
#include "link/noise.h"
#include "wifi_service.h"

static bool from_hex(const char *text, uint8_t *out, size_t len)
{
    if (!text || strlen(text) != len * 2) return false;
    for (size_t i = 0; i < len; ++i) {
        unsigned value = 0;
        for (int j = 0; j < 2; ++j) {
            const char c = (char)tolower((unsigned char)text[2 * i + j]);
            if (c >= '0' && c <= '9') value = value * 16 + (unsigned)(c - '0');
            else if (c >= 'a' && c <= 'f') value = value * 16 + (unsigned)(c - 'a' + 10);
            else return false;
        }
        out[i] = (uint8_t)value;
    }
    return true;
}

static void to_hex(const uint8_t *data, size_t len, char *out)
{
    static const char digits[] = "0123456789abcdef";
    for (size_t i = 0; i < len; ++i) {
        out[2 * i] = digits[data[i] >> 4];
        out[2 * i + 1] = digits[data[i] & 15];
    }
    out[2 * len] = '\0';
}

static const char *string_of(const cJSON *object, const char *name)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(object, name);
    return cJSON_IsString(item) ? item->valuestring : NULL;
}

static bool printable(const char *text, size_t max)
{
    const size_t len = strlen(text);
    if (!len || len > max) return false;
    for (size_t i = 0; i < len; ++i)
        if ((unsigned char)text[i] < 32 || text[i] == 127) return false;
    return true;
}

static void wifi_set(const char *json)
{
    cJSON *request = cJSON_Parse(json);
    const char *ssid = string_of(request, "ssid"), *password = string_of(request, "password");
    link_wifi_t wifi;
    memset(&wifi, 0, sizeof(wifi));
    const bool valid = ssid && password && printable(ssid, LINK_SSID_MAX) && strlen(password) <= LINK_PASSWORD_MAX &&
                       (!password[0] || strlen(password) >= 8);
    if (valid) {
        strcpy(wifi.ssid, ssid);
        strcpy(wifi.password, password);
    }
    if (password) noise_wipe((void *)password, strlen(password)); /* the parsed copy */
    cJSON_Delete(request);
    if (!valid) {
        link_printf("AD_WIFI_SET INVALID\n");
        return;
    }
    const esp_err_t result = wifi_service_set(&wifi);
    noise_wipe(&wifi, sizeof(wifi));
    link_printf("AD_WIFI_SET %s\n", result == ESP_OK ? "OK" : "STORAGE");
}

static void print_wifi_status(void)
{
    wifi_svc_status_t status;
    wifi_service_status(&status);
    cJSON *reply = cJSON_CreateObject();
    cJSON_AddStringToObject(reply, "type", "wifi");
    cJSON_AddStringToObject(reply, "state", wifi_service_state_name(status.state));
    cJSON_AddStringToObject(reply, "reason", wifi_service_reason_name(status.reason));
    cJSON_AddStringToObject(reply, "ssid", status.ssid);
    cJSON_AddStringToObject(reply, "ip", status.ip);
    cJSON_AddNumberToObject(reply, "rssi", status.rssi);
    cJSON_AddNumberToObject(reply, "channel", status.channel);
    cJSON_AddStringToObject(reply, "cp", status.cp_version);
    char *text = cJSON_PrintUnformatted(reply);
    if (text) {
        link_printf("%s\n", text);
        cJSON_free(text);
    }
    cJSON_Delete(reply);
}

static void print_networks(void)
{
    static const char *const states[] = {"idle", "running", "done", "failed"};
    wifi_svc_network_t networks[WIFI_SVC_NETWORKS_MAX];
    int count = 0;
    const wifi_svc_scan_t state = wifi_service_networks(networks, &count);
    cJSON *reply = cJSON_CreateObject();
    cJSON_AddStringToObject(reply, "type", "wifi_networks");
    cJSON_AddStringToObject(reply, "state", states[state]);
    cJSON *list = cJSON_AddArrayToObject(reply, "networks");
    for (int i = 0; i < count; ++i) {
        cJSON *item = cJSON_CreateObject();
        cJSON_AddStringToObject(item, "ssid", networks[i].ssid);
        cJSON_AddNumberToObject(item, "rssi", networks[i].rssi);
        cJSON_AddBoolToObject(item, "locked", networks[i].locked);
        cJSON_AddBoolToObject(item, "ghz5", networks[i].ghz5);
        cJSON_AddItemToArray(list, item);
    }
    char *text = cJSON_PrintUnformatted(reply);
    if (text) {
        link_printf("%s\n", text);
        cJSON_free(text);
    }
    cJSON_Delete(reply);
}

static void link_pair(const char *json)
{
    cJSON *request = cJSON_Parse(json);
    const char *id = string_of(request, "id"), *name = string_of(request, "name"), *role = string_of(request, "role");
    const char *key = string_of(request, "key");
    link_device_t device;
    memset(&device, 0, sizeof(device));
    const bool valid = from_hex(id, device.id, LINK_ID_LEN) && from_hex(key, device.key, 32) && name &&
                       printable(name, LINK_NAME_MAX) && role && (!strcmp(role, "pc") || !strcmp(role, "server"));
    if (valid) {
        strcpy(device.name, name);
        device.role = !strcmp(role, "pc") ? LINK_ROLE_PC : LINK_ROLE_SERVER;
    }
    if (key) noise_wipe((void *)key, strlen(key));
    cJSON_Delete(request);
    if (!valid) {
        noise_wipe(&device, sizeof(device));
        link_printf("AD_LINK_PAIR INVALID\n");
        return;
    }
    const esp_err_t result = link_store_pair(&device);
    link_server_drop(device.id); /* a new key: a session made with the old one ends */
    noise_wipe(&device, sizeof(device));
    link_printf("AD_LINK_PAIR %s\n", result == ESP_OK ? "OK" : result == ESP_ERR_NO_MEM ? "FULL" : "STORAGE");
}

static void link_list(void)
{
    link_device_t devices[LINK_DEVICES_MAX];
    const int count = link_store_devices(devices);
    cJSON *reply = cJSON_CreateObject();
    cJSON_AddStringToObject(reply, "type", "devices");
    cJSON *list = cJSON_AddArrayToObject(reply, "devices");
    for (int i = 0; i < count; ++i) {
        char id[2 * LINK_ID_LEN + 1];
        to_hex(devices[i].id, LINK_ID_LEN, id);
        cJSON *item = cJSON_CreateObject();
        cJSON_AddStringToObject(item, "id", id);
        cJSON_AddStringToObject(item, "name", devices[i].name);
        cJSON_AddStringToObject(item, "role", devices[i].role == LINK_ROLE_PC ? "pc" : "server");
        cJSON_AddBoolToObject(item, "online", link_server_device_online(devices[i].id));
        cJSON_AddItemToArray(list, item);
    }
    char *text = cJSON_PrintUnformatted(reply);
    if (text) {
        link_printf("%s\n", text);
        cJSON_free(text);
    }
    cJSON_Delete(reply);
}

bool link_command(const char *line)
{
    if (strncmp(line, "AD_WIFI_", 8) != 0 && strncmp(line, "AD_LINK_", 8) != 0) return false;
    if (!strncmp(line, "AD_WIFI_SET ", 12)) wifi_set(line + 12);
    else if (!strcmp(line, "AD_WIFI_CLEAR")) link_printf("AD_WIFI_CLEAR %s\n", wifi_service_clear() == ESP_OK ? "OK" : "STORAGE");
    else if (!strcmp(line, "AD_WIFI_STATUS")) print_wifi_status();
    else if (!strcmp(line, "AD_WIFI_SCAN")) link_printf("AD_WIFI_SCAN %s\n", wifi_service_scan() == ESP_OK ? "OK" : "FAILED");
    else if (!strcmp(line, "AD_WIFI_NETWORKS")) print_networks();
    else if (!strncmp(line, "AD_LINK_PAIR ", 13)) link_pair(line + 13);
    else if (!strncmp(line, "AD_LINK_FORGET ", 15)) {
        uint8_t id[LINK_ID_LEN];
        const bool known = from_hex(line + 15, id, LINK_ID_LEN) && link_store_forget(id) == ESP_OK;
        link_printf("AD_LINK_FORGET %s\n", known ? "OK" : "UNKNOWN");
        host_link_flush();  /* the answer first: a device that forgets itself is dropped right after */
        if (known) link_server_drop(id);
    } else if (!strcmp(line, "AD_LINK_LIST")) link_list();
    else return false;
    return true;
}

void link_add_info(cJSON *reply)
{
    wifi_svc_status_t status;
    wifi_service_status(&status);
    cJSON *wifi = cJSON_AddObjectToObject(reply, "wifi");
    cJSON_AddStringToObject(wifi, "state", wifi_service_state_name(status.state));
    cJSON_AddStringToObject(wifi, "ssid", status.ssid);
    cJSON_AddStringToObject(wifi, "ip", status.ip);
    cJSON_AddNumberToObject(wifi, "rssi", status.rssi);
    cJSON_AddStringToObject(reply, "link", host_link_control_name());
    link_device_t devices[LINK_DEVICES_MAX];
    cJSON_AddNumberToObject(reply, "devices", link_store_devices(devices));
    cJSON_AddNumberToObject(reply, "linkPort", LINK_PORT);
    cJSON_AddNumberToObject(reply, "wifiScan", 1); /* takes AD_WIFI_SCAN */
}

int link_wifi_line(char *out, size_t size)
{
    wifi_svc_status_t status;
    wifi_service_status(&status);
    static const char *const why[] = {"", "the Wi-Fi chip does not answer", "setup failed", "network not found",
                                      "wrong password", "no address from the router", "connection lost",
                                      "off after a crash", "settings could not be read"};
    const char *reason = (unsigned)status.reason < sizeof(why) / sizeof(why[0]) ? why[status.reason] : "";
    const int online = link_server_online();
    switch (status.state) {
    case WIFI_SVC_CONNECTED:  /* the address first: a long network name is what gets cut */
        snprintf(out, size, "%s %s \xC2\xB7 %s", online ? "On Wi-Fi" : "Wi-Fi ready", status.ip, status.ssid);
        break;
    case WIFI_SVC_CONNECTING:
        snprintf(out, size, "Wi-Fi: connecting to %s\xE2\x80\xA6", status.ssid);
        break;
    case WIFI_SVC_FAILED:
        snprintf(out, size, "Wi-Fi: %s", reason[0] ? reason : "could not connect");
        break;
    default:
        snprintf(out, size, "Wi-Fi off \xC2\xB7 set a network in the editor");
        break;
    }
    return (int)status.state;
}
