/* The flush speed test (FQ_FLUSH). Included at the end of frame_pipe.c: it times that file's own copies on its pipe_t.
 * Every function gives microseconds, or -1 when a copy failed, and leaves garbage in the back buffer. */

#define BENCH_RUNS 3

/* One flush as flush() does it, waited for, by the PPA or (no `ppa`) the DMA2D. */
static bool flush_tile(pipe_t *pipe, ppa_client_handle_t ppa, const void *src, int32_t w, int32_t h, int32_t x, int32_t y)
{
    if (ppa) {
        const ppa_srm_oper_config_t op = ppa_copy_op(pipe, src, h, w, 0, 0, x, y, h, w);
        return ppa_do_scale_rotate_mirror(ppa, &op) == ESP_OK;
    }
    return dma2d_copy_2d(pipe, src, (uint32_t)h, (uint32_t)w, 0, 0,
                         pipe->fb[pipe->back], (uint32_t)pipe->fb_w, (uint32_t)pipe->fb_h,
                         (uint32_t)x, (uint32_t)y, (uint32_t)h, (uint32_t)w, true, pipe->stripe_done) == ESP_OK &&
           xSemaphoreTake(pipe->stripe_done, pdMS_TO_TICKS(PPA_TIMEOUT_MS)) == pdTRUE;
}

/* One full frame of flushes from a draw buffer: tiles of `h` landscape lines (turned row length) by `w` columns. */
static int64_t flush_frame(pipe_t *pipe, ppa_client_handle_t ppa, int32_t w, int32_t h)
{
    if (!ppa && !pipe_has_dma2d(pipe)) {
        return -1;
    }
    const void *src = pipe->display->buf_1->data;
    const int64_t start = esp_timer_get_time();
    for (int32_t x = 0; x + h <= pipe->fb_w; x += h) {      /* landscape rows = panel x */
        for (int32_t y = 0; y + w <= pipe->fb_h; y += w) {  /* landscape columns = panel rows */
            if (!flush_tile(pipe, ppa, src, w, h, x, y)) {
                return -1;
            }
        }
    }
    return esp_timer_get_time() - start;
}

/* One PSRAM to PSRAM copy, front frame buffer into the back one: a panel block `w` x `h` at (x, y). */
static int64_t copy_psram(pipe_t *pipe, ppa_client_handle_t ppa, int32_t x, int32_t y, int32_t w, int32_t h)
{
    const ppa_srm_oper_config_t op = ppa_copy_op(pipe, pipe->fb[!pipe->back], pipe->fb_w, pipe->fb_h, x, y, x, y, w, h);
    const int64_t start = esp_timer_get_time();
    return ppa_do_scale_rotate_mirror(ppa, &op) == ESP_OK ? esp_timer_get_time() - start : -1;
}

/* The faster of two runs; INT64_MAX: none has finished yet. */
static int64_t faster(int64_t best, int64_t us)
{
    return us >= 0 && us < best ? us : best;
}

/* Every tile shape that fits a draw buffer, in milliseconds scaled to the whole frame, as "<engine>_<w>x<h>". */
static size_t bench_shapes(pipe_t *pipe, ppa_client_handle_t ppa, const char *engine, char *json, size_t size, size_t used)
{
    static const struct { int32_t w, h; } shapes[] = {
        {1280, 32}, {640, 64}, {160, 256}, {157, 177}, {128, 320}, {80, 512}, {51, 800},
    };
    for (size_t i = 0; i < sizeof(shapes) / sizeof(shapes[0]); ++i) {
        const int32_t w = shapes[i].w, h = shapes[i].h;
        if ((uint32_t)(w * h) > pipe->buffer_px) {
            continue;
        }
        int64_t best = INT64_MAX;
        for (int run = 0; run < BENCH_RUNS; ++run) {
            best = faster(best, flush_frame(pipe, ppa, w, h));
        }
        const int32_t full = (pipe->fb_w / h) * h * (pipe->fb_h / w) * w;
        used = json_append(json, size, used, "%s\"%s_%dx%d\":%.2f", used > 1 ? "," : "", engine, (int)w, (int)h,
                           best == INT64_MAX ? -1.0 : best / 1000.0 * (pipe->fb_w * pipe->fb_h) / (double)full);
    }
    return used;
}

int frame_pipe_bench_flush(char *json, size_t size)
{
    pipe_t *pipe = &s_pipe;
    if (!pipe->display) {
        return (int)json_append(json, size, 0, "{}");
    }
    size_t used = json_append(json, size, 0, "{");
    used = bench_shapes(pipe, NULL, "d2d", json, size, used);
    static const struct { ppa_data_burst_length_t length; const char *name; } bursts[] = {
        {PPA_DATA_BURST_LENGTH_64, "b64"}, {PPA_DATA_BURST_LENGTH_128, "b128"},
    };
    for (int b = 0; b < 2; ++b) {
        const ppa_client_config_t config = {
            .oper_type = PPA_OPERATION_SRM,
            .max_pending_trans_num = 1,
            .data_burst_length = bursts[b].length,
        };
        ppa_client_handle_t ppa = NULL;
        if (ppa_register_client(&config, &ppa) != ESP_OK) {
            continue;
        }
        used = bench_shapes(pipe, ppa, bursts[b].name, json, size, used);
        /* PSRAM to PSRAM: the keys area of a swipe (706 x 1120 panel pixels), the whole screen, a 64-row step. */
        static const struct { int32_t x, y, w, h; const char *name; } blocks[] = {
            {18, 132, 706, 1120, "keys"}, {0, 0, 800, 1280, "full"}, {0, 0, 800, 64, "rows64"},
        };
        for (size_t i = 0; i < sizeof(blocks) / sizeof(blocks[0]); ++i) {
            int64_t best = INT64_MAX;
            for (int run = 0; run < BENCH_RUNS; ++run) {
                best = faster(best, copy_psram(pipe, ppa, blocks[i].x, blocks[i].y, blocks[i].w, blocks[i].h));
            }
            used = json_append(json, size, used, ",\"%s_psram_%s\":%.2f", bursts[b].name, blocks[i].name,
                               best == INT64_MAX ? -1.0 : best / 1000.0);
        }
        ppa_unregister_client(ppa);
    }
    return (int)json_append(json, size, used, "}");
}
