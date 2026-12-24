/* Overnight experiment, never for main: how fast pictures arrive over Wi-Fi and through the JPEG decoder.
 * Message: mode 'S' (throw away) or 'J' (decode) + u32 length + bytes. Answer: u32 receive us, decode us, error. */
#include <string.h>
#include "driver/jpeg_decode.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"
#include "lwip/sockets.h"

#define IN_MAX (1024 * 1024)
static bool all(int fd, void *to, size_t n)
{
    uint8_t *p = to;
    while (n) { const int r = recv(fd, p, n, 0); if (r <= 0) return false; p += r; n -= r; }
    return true;
}
static void speed_task(void *arg)
{
    jpeg_decoder_handle_t jpeg = NULL;
    const jpeg_decode_engine_cfg_t engine = {.timeout_ms = 200};
    size_t in_size = 0, out_size = 0;
    const jpeg_decode_memory_alloc_cfg_t in_cfg = {.buffer_direction = JPEG_DEC_ALLOC_INPUT_BUFFER}, out_cfg = {.buffer_direction = JPEG_DEC_ALLOC_OUTPUT_BUFFER};
    uint8_t *in = jpeg_alloc_decoder_mem(IN_MAX, &in_cfg, &in_size), *out = jpeg_alloc_decoder_mem(800 * 1280 * 2, &out_cfg, &out_size);
    const esp_err_t made = jpeg_new_decoder_engine(&engine, &jpeg);
    ESP_LOGI("speed", "engine %s in %p out %p heap %u", esp_err_to_name(made), in, out, (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    const int server = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(5748), .sin_addr.s_addr = htonl(INADDR_ANY)};
    bind(server, (struct sockaddr *)&a, sizeof(a)); listen(server, 1);
    for (;;) {
        const int fd = accept(server, NULL, NULL);
        if (fd < 0) { vTaskDelay(100); continue; }
        const int one = 1; setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
        uint8_t mode; uint32_t n;
        while (all(fd, &mode, 1) && all(fd, &n, 4) && n <= IN_MAX) {
            const int64_t t = esp_timer_get_time();
            if (!all(fd, in, n)) break;
            const int64_t got = esp_timer_get_time();
            uint32_t reply[3] = {(uint32_t)(got - t), 0, 0}, made_size = 0;
            if (mode == 'J') {
                const jpeg_decode_cfg_t cfg = {.output_format = JPEG_DECODE_OUT_FORMAT_RGB565, .rgb_order = JPEG_DEC_RGB_ELEMENT_ORDER_BGR, .conv_std = JPEG_YUV_RGB_CONV_STD_BT601};
                reply[2] = jpeg_decoder_process(jpeg, &cfg, in, n, out, out_size, &made_size);
                reply[1] = (uint32_t)(esp_timer_get_time() - got);
            }
            send(fd, reply, sizeof(reply), 0);
        }
        close(fd);
    }
}
void speed_bench_start(void) { xTaskCreatePinnedToCoreWithCaps(speed_task, "speed", 8192, NULL, 4, NULL, 1, MALLOC_CAP_SPIRAM); }
