#include "link_store.h"

#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "noise.h"
#include "nvs.h"

static const char *NAMESPACE = "link";
static SemaphoreHandle_t s_lock;
static link_device_t s_devices[LINK_DEVICES_MAX];

static void key_name(int index, char name[8]) { memcpy(name, "dev0", 5); name[3] = (char)('0' + index); }

void link_store_load(void)
{
    if (!s_lock) s_lock = xSemaphoreCreateMutex();
    nvs_handle_t handle;
    memset(s_devices, 0, sizeof(s_devices));
    if (nvs_open(NAMESPACE, NVS_READONLY, &handle) != ESP_OK) return;
    for (int i = 0; i < LINK_DEVICES_MAX; ++i) {
        char name[8];
        key_name(i, name);
        size_t size = sizeof(link_device_t);
        if (nvs_get_blob(handle, name, &s_devices[i], &size) != ESP_OK || size != sizeof(link_device_t))
            memset(&s_devices[i], 0, sizeof(link_device_t));
        s_devices[i].name[LINK_NAME_MAX] = '\0';
    }
    nvs_close(handle);
}

static esp_err_t save(int index)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open(NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) return err;
    char name[8];
    key_name(index, name);
    if (s_devices[index].used) err = nvs_set_blob(handle, name, &s_devices[index], sizeof(link_device_t));
    else {
        err = nvs_erase_key(handle, name);
        if (err == ESP_ERR_NVS_NOT_FOUND) err = ESP_OK;
    }
    if (err == ESP_OK) err = nvs_commit(handle);
    nvs_close(handle);
    return err;
}

bool link_store_find(const uint8_t id[LINK_ID_LEN], link_device_t *out)
{
    bool found = false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int i = 0; i < LINK_DEVICES_MAX && !found; ++i)
        if (s_devices[i].used && memcmp(s_devices[i].id, id, LINK_ID_LEN) == 0) {
            *out = s_devices[i];
            found = true;
        }
    xSemaphoreGive(s_lock);
    return found;
}

bool link_store_current(const link_device_t *device)
{
    bool current = false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int i = 0; i < LINK_DEVICES_MAX && !current; ++i)
        current = s_devices[i].used && s_devices[i].role == device->role &&
                  memcmp(s_devices[i].id, device->id, LINK_ID_LEN) == 0 &&
                  memcmp(s_devices[i].key, device->key, sizeof(device->key)) == 0;
    xSemaphoreGive(s_lock);
    return current;
}

esp_err_t link_store_pair(const link_device_t *device)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    int index = -1;
    for (int i = 0; i < LINK_DEVICES_MAX && index < 0; ++i)
        if (s_devices[i].used && memcmp(s_devices[i].id, device->id, LINK_ID_LEN) == 0) index = i;
    for (int i = 0; i < LINK_DEVICES_MAX && index < 0; ++i)
        if (!s_devices[i].used) index = i;
    esp_err_t err = ESP_ERR_NO_MEM;
    if (index >= 0) {
        const link_device_t before = s_devices[index];
        s_devices[index] = *device;
        s_devices[index].used = 1;
        err = save(index);
        if (err != ESP_OK) s_devices[index] = before;
        noise_wipe((void *)&before, sizeof(before));
    }
    xSemaphoreGive(s_lock);
    return err;
}

esp_err_t link_store_forget(const uint8_t id[LINK_ID_LEN])
{
    esp_err_t err = ESP_ERR_NOT_FOUND;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int i = 0; i < LINK_DEVICES_MAX; ++i)
        if (s_devices[i].used && memcmp(s_devices[i].id, id, LINK_ID_LEN) == 0) {
            link_device_t before = s_devices[i];
            noise_wipe(&s_devices[i], sizeof(link_device_t));
            err = save(i);
            if (err != ESP_OK) s_devices[i] = before;  /* flash still has it, so a restart would bring it back */
            noise_wipe(&before, sizeof(before));
        }
    xSemaphoreGive(s_lock);
    return err;
}

int link_store_devices(link_device_t out[LINK_DEVICES_MAX])
{
    int count = 0;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int i = 0; i < LINK_DEVICES_MAX; ++i)
        if (s_devices[i].used) {
            out[count] = s_devices[i];
            memset(out[count].key, 0, sizeof(out[count].key));
            count++;
        }
    xSemaphoreGive(s_lock);
    return count;
}

bool link_store_has_role(int role)
{
    bool found = false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int i = 0; i < LINK_DEVICES_MAX && !found; ++i) found = s_devices[i].used && s_devices[i].role == role;
    xSemaphoreGive(s_lock);
    return found;
}

bool link_store_wifi(link_wifi_t *out)
{
    nvs_handle_t handle;
    memset(out, 0, sizeof(*out));
    if (nvs_open(NAMESPACE, NVS_READONLY, &handle) != ESP_OK) return false;
    size_t size = sizeof(*out);
    const bool ok = nvs_get_blob(handle, "wifi", out, &size) == ESP_OK && size == sizeof(*out) && out->ssid[0];
    nvs_close(handle);
    out->ssid[LINK_SSID_MAX] = out->password[LINK_PASSWORD_MAX] = '\0';
    if (!ok) memset(out, 0, sizeof(*out));
    return ok;
}

esp_err_t link_store_set_wifi(const link_wifi_t *wifi)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open(NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) return err;
    err = nvs_set_blob(handle, "wifi", wifi, sizeof(*wifi));
    if (err == ESP_OK) err = nvs_commit(handle);
    nvs_close(handle);
    return err;
}

esp_err_t link_store_clear_wifi(void)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open(NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) return err;
    err = nvs_erase_key(handle, "wifi");
    if (err == ESP_ERR_NVS_NOT_FOUND) err = ESP_OK;
    if (err == ESP_OK) err = nvs_commit(handle);
    nvs_close(handle);
    return err;
}
