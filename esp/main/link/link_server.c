#include "link_server.h"

#include <errno.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "host_link.h"
#include "link_store.h"
#include "lwip/sockets.h"
#include "noise.h"

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

static const char *TAG = "link";
static const char PROLOGUE[] = "tessera-link 1";
#define HELLO_LEN (4 + LINK_ID_LEN + 2)
#define HANDSHAKE_US (3LL * 1000000)
#define LINK_TASK_PRIORITY 5 /* the console's: network work never waits behind a frame (docs/WIFI.md, cores) */
#define LINK_CORE 1

typedef struct {
    int fd;                 /* -1 when free */
    uint8_t id[LINK_ID_LEN];
    uint32_t session;       /* host_link's number once lines may flow, else 0; this and `send` under send_lock */
    noise_cipher_t send;
    SemaphoreHandle_t send_lock;
    uint8_t *frame;         /* 2 + LINK_FRAME_MAX + tag: one encrypted message on its way out */
} slot_t;

static SemaphoreHandle_t s_lock;
static slot_t s_slots[HOST_LINK_SOURCES]; /* [0] is USB */
static bool s_started;
static int s_connections; /* accepted, still in a task (handshaking or in a slot) */

static void random_bytes(uint8_t *out, size_t len)
{
    for (size_t i = 0; i < len; i += 4) {
        const uint32_t word = esp_random();
        memcpy(out + i, &word, len - i < 4 ? len - i : 4);
    }
}

/* Reads exactly n bytes before `until` (esp_timer µs). The socket has a 1 s receive timeout. */
static bool read_exact(int fd, uint8_t *out, size_t n, int64_t until)
{
    size_t got = 0;
    while (got < n) {
        const int r = recv(fd, out + got, n - got, 0);
        if (r > 0) {
            got += (size_t)r;
            continue;
        }
        if (r == 0) return false;
        if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) return false;
        if (esp_timer_get_time() >= until) return false;
    }
    return true;
}

static bool send_all(int fd, const uint8_t *data, size_t len)
{
    while (len) {
        const int r = send(fd, data, len, MSG_NOSIGNAL);
        if (r <= 0) {
            if (r < 0 && (errno == EINTR || errno == EAGAIN)) {
                vTaskDelay(1);
                continue;
            }
            return false;
        }
        data += r;
        len -= (size_t)r;
    }
    return true;
}

/* host_link calls this from the console task to send its output to a session. The slot may have passed to another
 * device since host_link chose it: that one must not get the bytes. */
static void session_send(int index, uint32_t session, const uint8_t *data, size_t len)
{
    slot_t *slot = &s_slots[index];
    xSemaphoreTake(slot->send_lock, portMAX_DELAY);
    if (slot->session != session) {
        xSemaphoreGive(slot->send_lock);
        return;
    }
    bool ok = true;
    while (ok && len) {
        const size_t chunk = len < LINK_FRAME_MAX ? len : LINK_FRAME_MAX;
        const size_t sealed = chunk + NOISE_TAG_LEN;
        slot->frame[0] = (uint8_t)(sealed >> 8);
        slot->frame[1] = (uint8_t)sealed;
        noise_encrypt(&slot->send, data, chunk, slot->frame + 2);
        ok = send_all(slot->fd, slot->frame, 2 + sealed);
        data += chunk;
        len -= chunk;
    }
    if (!ok) shutdown(slot->fd, SHUT_RDWR); /* its task sees the error and closes the session */
    xSemaphoreGive(slot->send_lock);
}

/* A free slot, after ending an older session of the same device. -1 when all are busy. */
static int claim_slot(const uint8_t id[LINK_ID_LEN], int fd)
{
    for (int attempt = 0; attempt < 40; ++attempt) {
        int free_slot = -1;
        xSemaphoreTake(s_lock, portMAX_DELAY);
        for (int i = 1; i < HOST_LINK_SOURCES; ++i) {
            if (s_slots[i].fd >= 0 && memcmp(s_slots[i].id, id, LINK_ID_LEN) == 0) shutdown(s_slots[i].fd, SHUT_RDWR);
            else if (s_slots[i].fd < 0 && free_slot < 0) free_slot = i;
        }
        if (free_slot > 0) {
            s_slots[free_slot].fd = fd;
            memcpy(s_slots[free_slot].id, id, LINK_ID_LEN);
        }
        xSemaphoreGive(s_lock);
        if (free_slot > 0) return free_slot;
        vTaskDelay(pdMS_TO_TICKS(50)); /* the replaced session is closing */
    }
    return -1;
}

/* Lets the device's lines through, unless it was forgotten or paired anew during the handshake. link_server_drop takes
 * s_lock after the store changed, so either this sees the change or the drop sees this session. */
static bool session_begin(int index, const link_device_t *device, noise_cipher_t *send_cipher)
{
    slot_t *slot = &s_slots[index];
    xSemaphoreTake(slot->send_lock, portMAX_DELAY);
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (link_store_current(device)) {
        slot->send = *send_cipher;
        slot->session = host_link_session_open(index, (link_role_t)device->role, session_send);
    }
    const bool open = slot->session != 0;
    xSemaphoreGive(s_lock);
    xSemaphoreGive(slot->send_lock);
    return open;
}

static void session_task(void *arg)
{
    const int fd = (int)(intptr_t)arg;
    const struct timeval second = {.tv_sec = 1, .tv_usec = 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &second, sizeof(second));
    const int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));

    uint8_t hello[HELLO_LEN], msg1[NOISE_MSG1_LEN], reply[2 + NOISE_MSG2_LEN], e_secret[32];
    uint8_t prologue[sizeof(PROLOGUE) - 1 + LINK_ID_LEN];
    link_device_t device = {0};
    noise_cipher_t recv_cipher = {0}, send_cipher = {0};
    int index = -1;
    uint8_t *in = NULL;
    const int64_t until = esp_timer_get_time() + HANDSHAKE_US;
    /* Anything wrong in the handshake closes the connection without a word. */
    if (!read_exact(fd, hello, sizeof(hello), until) || memcmp(hello, "TSL1", 4) != 0) goto done;
    if (((size_t)hello[4 + LINK_ID_LEN] << 8 | hello[5 + LINK_ID_LEN]) != NOISE_MSG1_LEN) goto done;
    if (!read_exact(fd, msg1, sizeof(msg1), until)) goto done;
    if (!link_store_find(hello + 4, &device)) {
        ESP_LOGW(TAG, "a device that is not paired tried to connect");
        goto done;
    }
    memcpy(prologue, PROLOGUE, sizeof(PROLOGUE) - 1);
    memcpy(prologue + sizeof(PROLOGUE) - 1, device.id, LINK_ID_LEN);
    random_bytes(e_secret, sizeof(e_secret));
    const int verified = noise_respond(device.key, prologue, sizeof(prologue), msg1, e_secret, reply + 2, &send_cipher,
                                      &recv_cipher);
    noise_wipe(e_secret, sizeof(e_secret));
    if (verified != 0) {
        ESP_LOGW(TAG, "%s: the key did not match", device.name);
        goto done;
    }
    reply[0] = 0;
    reply[1] = NOISE_MSG2_LEN;
    index = claim_slot(device.id, fd);
    if (index < 0) goto done;
    if (!send_all(fd, reply, sizeof(reply))) goto done;
    in = (uint8_t *)heap_caps_malloc(LINK_FRAME_MAX + NOISE_TAG_LEN, MALLOC_CAP_SPIRAM);
    uint8_t *plain = (uint8_t *)heap_caps_malloc(LINK_FRAME_MAX, MALLOC_CAP_SPIRAM);
    if (!in || !plain) {
        heap_caps_free(plain);
        goto done;
    }
    const bool open = session_begin(index, &device, &send_cipher);
    noise_wipe(&send_cipher, sizeof(send_cipher));
    noise_wipe(device.key, sizeof(device.key));
    if (!open) {
        ESP_LOGW(TAG, "%s: its pairing changed while it connected", device.name);
        heap_caps_free(plain);
        goto done;
    }
    ESP_LOGI(TAG, "%s connected", device.name);
    for (;;) {
        uint8_t header[2];
        /* No byte for 6 s: the device is gone (the host sends AD_PING every second). */
        const int64_t idle_until = esp_timer_get_time() + HOST_LINK_IDLE_US;
        if (!read_exact(fd, header, 2, idle_until)) break;
        const size_t len = (size_t)header[0] << 8 | header[1];
        if (len < NOISE_TAG_LEN || len > LINK_FRAME_MAX + NOISE_TAG_LEN) break;
        if (!read_exact(fd, in, len, esp_timer_get_time() + HOST_LINK_IDLE_US)) break;
        if (noise_decrypt(&recv_cipher, in, len, plain) != 0) {
            ESP_LOGW(TAG, "%s: a message did not verify", device.name);
            break;
        }
        if (!host_link_session_deliver(index, plain, len - NOISE_TAG_LEN)) break;
    }
    ESP_LOGI(TAG, "%s disconnected", device.name);
    noise_wipe(plain, LINK_FRAME_MAX);
    heap_caps_free(plain);
done:
    if (index > 0) {
        host_link_session_close(index);
        xSemaphoreTake(s_slots[index].send_lock, portMAX_DELAY);
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_slots[index].fd = -1;
        s_slots[index].session = 0;
        noise_wipe(&s_slots[index].send, sizeof(noise_cipher_t));
        xSemaphoreGive(s_lock);
        xSemaphoreGive(s_slots[index].send_lock);
    }
    noise_wipe(&recv_cipher, sizeof(recv_cipher));
    noise_wipe(&send_cipher, sizeof(send_cipher));
    noise_wipe(device.key, sizeof(device.key));
    heap_caps_free(in);
    shutdown(fd, SHUT_RDWR);
    close(fd);
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_connections--;
    xSemaphoreGive(s_lock);
    vTaskDelete(NULL);
}

static void listen_task(void *arg)
{
    const uint16_t port = (uint16_t)(uintptr_t)arg;
    for (;;) {
        const int server = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (server < 0) {
            vTaskDelay(pdMS_TO_TICKS(1000));
            continue;
        }
        const int one = 1;
        setsockopt(server, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
        struct sockaddr_in address;
        memset(&address, 0, sizeof(address));
        address.sin_family = AF_INET;
        address.sin_port = htons(port);
        address.sin_addr.s_addr = htonl(INADDR_ANY);
        if (bind(server, (struct sockaddr *)&address, sizeof(address)) != 0 || listen(server, 4) != 0) {
            ESP_LOGW(TAG, "port %u: errno %d", port, errno);
            close(server);
            vTaskDelay(pdMS_TO_TICKS(2000));
            continue;
        }
        ESP_LOGI(TAG, "listening on port %u", port);
        for (;;) {
            const int fd = accept(server, NULL, NULL);
            if (fd < 0) {
                vTaskDelay(pdMS_TO_TICKS(100));
                continue;
            }
            xSemaphoreTake(s_lock, portMAX_DELAY);
            const bool room = s_connections < HOST_LINK_SESSIONS + 2; /* +2: a reconnect while the old one closes */
            if (room) s_connections++;
            xSemaphoreGive(s_lock);
            if (!room || xTaskCreatePinnedToCore(session_task, "link_session", 6144, (void *)(intptr_t)fd,
                                                 LINK_TASK_PRIORITY, NULL, LINK_CORE) != pdPASS) {
                if (room) {
                    xSemaphoreTake(s_lock, portMAX_DELAY);
                    s_connections--;
                    xSemaphoreGive(s_lock);
                }
                close(fd);
            }
        }
    }
}

void link_server_start(uint16_t port)
{
    if (s_started) return;
    s_lock = xSemaphoreCreateMutex();
    for (int i = 0; i < HOST_LINK_SOURCES; ++i) {
        s_slots[i].fd = -1;
        s_slots[i].send_lock = xSemaphoreCreateMutex();
        s_slots[i].frame = (uint8_t *)heap_caps_malloc(2 + LINK_FRAME_MAX + NOISE_TAG_LEN, MALLOC_CAP_SPIRAM);
    }
    s_started = xTaskCreatePinnedToCore(listen_task, "link_listen", 4096, (void *)(uintptr_t)port, LINK_TASK_PRIORITY,
                                        NULL, LINK_CORE) == pdPASS;
}

int link_server_online(void)
{
    if (!s_started) return 0;
    int count = 0;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int i = 1; i < HOST_LINK_SOURCES; ++i) count += s_slots[i].fd >= 0;
    xSemaphoreGive(s_lock);
    return count;
}

bool link_server_device_online(const uint8_t id[LINK_ID_LEN])
{
    if (!s_started) return false;
    bool online = false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int i = 1; i < HOST_LINK_SOURCES; ++i)
        online |= s_slots[i].fd >= 0 && memcmp(s_slots[i].id, id, LINK_ID_LEN) == 0;
    xSemaphoreGive(s_lock);
    return online;
}

void link_server_drop(const uint8_t id[LINK_ID_LEN])
{
    if (!s_started) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int i = 1; i < HOST_LINK_SOURCES; ++i)
        if (s_slots[i].fd >= 0 && memcmp(s_slots[i].id, id, LINK_ID_LEN) == 0) {
            host_link_session_close(i); /* now: lines it already sent are not handled any more */
            shutdown(s_slots[i].fd, SHUT_RDWR);
        }
    xSemaphoreGive(s_lock);
}
