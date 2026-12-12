// The virtual panel: esp/main/main.cpp's app_main() and esp/components/tessera_ws10 on a PC, unchanged.
//
// Started by tests/virtual_panel.py, which owns the pseudo-terminal the host opens (the board's CH343 port) and
// restarts this process when the firmware restarts. Environment:
//   SIM_DIR            flash, settings and logs (kept across restarts)          default "."
//   SIM_LINK_FD        the host link (a socket from the supervisor)              default: stdin and stdout
//   SIM_CONTROL        abstract unix socket name for the control channel        default "tessera-sim-<pid>"
//   SIM_RESET_REASON   esp_reset_reason_t of this boot                           default 1 (power on)
//   SIM_SPEED, SIM_FROZEN, SIM_SEED, SIM_FAULTS, SIM_STACK_FACTOR, SIM_WDT_SCALE, SIM_TOUCH_ADDR, SIM_CHIP_REV,
//   SIM_FORMAT_MS      see sim_runtime.cpp and sim_hw.cpp
//
// Control channel: one JSON object per line in, one per line out. Commands are listed in docs/TESTING.md.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>
#include <csignal>
#include <execinfo.h>
#include <pthread.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "bsp/esp-bsp.h"
#include "cJSON.h"
#include "sim.h"
#include "sim_internal.h"
#include "sdkconfig.h"
#include "freertos/task.h"

extern "C" void app_main(void);

static void main_task(void *) {
    app_main();
    vTaskDelete(nullptr);  // as ESP-IDF does when app_main returns
}

static std::string json_string(const std::string &text) {
    cJSON *s = cJSON_CreateString(text.c_str());
    char *out = cJSON_PrintUnformatted(s);
    std::string result = out ? out : "\"\"";
    cJSON_free(out);
    cJSON_Delete(s);
    return result;
}

static std::string state_json() {
    const SimHwState hw = sim_hw_state();
    double speed;
    bool frozen;
    int64_t wall_base;
    sim_clock_info(&speed, &frozen, &wall_base);
    std::string out = "{";
    char buf[1024];
    snprintf(buf, sizeof(buf),
             "\"uptime_us\":%lld,\"wall_us\":%lld,\"speed\":%g,\"frozen\":%s,\"reset\":%u,\"backlight\":%d,"
             "\"panel_power\":%d,\"panel_on\":%s,\"panel_sleeping\":%s,\"touch_address\":%d,\"dsi\":{\"lanes\":%d,"
             "\"lane_mbps\":%d,\"ldo_mv\":%d,\"dpi_mhz\":%d,\"fbs\":%d,\"color_bits\":%d,\"refresh_hz\":%.2f,"
             "\"load\":%.3f},\"display\":{\"rotation\":%d,\"sw_rotate\":%s,\"avoid_tearing\":%s,\"double_buffer\":%s,"
             "\"draw_buffer_px\":%u},\"gdma_prio\":[%d,%d],",
             static_cast<long long>(sim_now_us()), static_cast<long long>(wall_base + sim_now_us()), speed,
             frozen ? "true" : "false", sim_reset_reason(), hw.backlight, hw.panel_power, hw.panel_on ? "true" : "false",
             hw.panel_sleeping ? "true" : "false", hw.touch_address, hw.dsi_lanes, hw.dsi_lane_mbps, hw.ldo_mv,
             hw.dpi_clock_mhz, hw.num_fbs, hw.color_bits, hw.refresh_hz, hw.dsi_load, CONFIG_TESSERA_DISPLAY_ROTATION,
             hw.sw_rotate ? "true" : "false", hw.avoid_tearing ? "true" : "false", hw.double_buffer ? "true" : "false",
             hw.draw_buffer_px, hw.gdma_prio[0], hw.gdma_prio[1]);
    out += buf;
    out += "\"counters\":{";
    bool first = true;
    for (const auto &c : sim_counters()) {
        out += (first ? "" : ",") + json_string(c.first) + ":" + std::to_string(c.second);
        first = false;
    }
    out += "},\"faults\":{";
    first = true;
    for (const auto &f : sim_faults()) {
        out += (first ? "" : ",") + json_string(f.first) + ":" + std::to_string(f.second);
        first = false;
    }
    out += "},\"tasks\":[";
    first = true;
    for (const auto &t : sim_task_stacks()) {
        snprintf(buf, sizeof(buf), "{\"name\":%s,\"requested\":%u,\"allocated\":%zu,\"used\":%zu,\"core\":%d,\"prio\":%d,\"running\":%s}",
                 json_string(t.name).c_str(), t.requested, t.allocated, t.used, t.core, t.priority, t.running ? "true" : "false");
        out += (first ? "" : ",") + std::string(buf);
        first = false;
    }
    out += "],\"ota\":" + sim_ota_state() + "}";
    return out;
}

static std::string handle(const std::string &line) {
    cJSON *request = cJSON_Parse(line.c_str());
    const cJSON *cmd = cJSON_GetObjectItemCaseSensitive(request, "cmd");
    std::string reply;
    auto number = [&](const char *name, double fallback) {
        const cJSON *item = cJSON_GetObjectItemCaseSensitive(request, name);
        return cJSON_IsNumber(item) ? item->valuedouble : fallback;
    };
    if (!cJSON_IsString(cmd)) {
        reply = "{\"ok\":false,\"error\":\"no cmd\"}";
    } else if (!strcmp(cmd->valuestring, "ping")) {
        reply = "{\"ok\":true,\"pid\":" + std::to_string(getpid()) + "}";
    } else if (!strcmp(cmd->valuestring, "state")) {
        reply = "{\"ok\":true,\"state\":" + state_json() + "}";
    } else if (!strcmp(cmd->valuestring, "stats")) {
        const cJSON *reset = cJSON_GetObjectItemCaseSensitive(request, "reset");
        reply = "{\"ok\":true,\"stats\":" + sim_frame_stats_json(cJSON_IsTrue(reset)) + "}";
    } else if (!strcmp(cmd->valuestring, "reset_counters")) {
        sim_counters_reset();
        sim_frame_stats_reset();
        reply = "{\"ok\":true}";
    } else if (!strcmp(cmd->valuestring, "touch")) {
        std::vector<std::pair<int, int>> points;
        const cJSON *list = cJSON_GetObjectItemCaseSensitive(request, "points");
        const cJSON *point = nullptr;
        cJSON_ArrayForEach(point, list) {
            if (cJSON_GetArraySize(point) == 2)
                points.push_back({cJSON_GetArrayItem(point, 0)->valueint, cJSON_GetArrayItem(point, 1)->valueint});
        }
        sim_touch_set(points);
        reply = "{\"ok\":true}";
    } else if (!strcmp(cmd->valuestring, "clock")) {
        const cJSON *freeze = cJSON_GetObjectItemCaseSensitive(request, "freeze");
        sim_clock_set(number("speed", 0), cJSON_IsBool(freeze) ? cJSON_IsTrue(freeze) : -1);
        const double advance_ms = number("advance_ms", 0);
        if (advance_ms > 0) sim_clock_advance(static_cast<int64_t>(advance_ms * 1000));
        reply = "{\"ok\":true,\"uptime_us\":" + std::to_string(sim_now_us()) + "}";
    } else if (!strcmp(cmd->valuestring, "screenshot")) {
        const cJSON *path = cJSON_GetObjectItemCaseSensitive(request, "path");
        const bool ok = cJSON_IsString(path) && sim_screenshot(path->valuestring);
        reply = ok ? "{\"ok\":true,\"w\":800,\"h\":1280,\"format\":\"rgb565le\"}" : "{\"ok\":false,\"error\":\"no frame buffer yet, or the path cannot be written (use an absolute path)\"}";
    } else if (!strcmp(cmd->valuestring, "draw_path")) {
        // Stripes drawn turned (default) or upright and turned by the PPA; the whole screen is redrawn. For pixel
        // comparisons between the two.
        const cJSON *turned = cJSON_GetObjectItemCaseSensitive(request, "turned");
        if (cJSON_IsBool(turned) && bsp_display_lock(2000)) {
            bsp_display_set_turned(cJSON_IsTrue(turned));
            bsp_display_unlock();
        }
        reply = std::string("{\"ok\":true,\"turned\":") + (bsp_display_draws_turned() ? "true" : "false") + "}";
    } else if (!strcmp(cmd->valuestring, "glide")) {
        // Swipe frames put together from the pictures (default), or drawn by LVGL: for pixel comparisons between the two.
        const cJSON *on = cJSON_GetObjectItemCaseSensitive(request, "on");
        if (cJSON_IsBool(on) && bsp_display_lock(2000)) {
            bsp_display_allow_glide(cJSON_IsTrue(on));
            bsp_display_unlock();
        }
        reply = "{\"ok\":true}";
    } else if (!strcmp(cmd->valuestring, "redraw_bench")) {
        reply = "{\"ok\":true,\"bench\":" + sim_redraw_bench(static_cast<int>(number("count", 5))) + ",\"instr\":" +
                std::to_string(sim_instructions()) + "}";
    } else if (!strcmp(cmd->valuestring, "settle")) {
        // With a frozen clock: wait (on this PC) until the LVGL task has done everything due at the panel's current time.
        // A test that moves the clock and settles each step gets the same frames whatever the speed of this PC.
        reply = std::string("{\"ok\":") + (sim_lvgl_settled(static_cast<int>(number("timeout_ms", 2000))) ? "true" : "false") + "}";
    } else if (!strcmp(cmd->valuestring, "instr")) {
        reply = "{\"ok\":true,\"instr\":" + std::to_string(sim_instructions()) + "}";
    } else if (!strcmp(cmd->valuestring, "ui_text")) {
        reply = "{\"ok\":true,\"ui\":" + sim_ui_text() + "}";
    } else if (!strcmp(cmd->valuestring, "ui_tree")) {
        reply = "{\"ok\":true,\"tree\":" + sim_ui_tree(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(request, "all"))) + "}";
    } else if (!strcmp(cmd->valuestring, "fault")) {
        const cJSON *name = cJSON_GetObjectItemCaseSensitive(request, "name");
        if (cJSON_IsString(name)) sim_fault_arm(name->valuestring, static_cast<int>(number("count", 1)));
        reply = cJSON_IsString(name) ? "{\"ok\":true}" : "{\"ok\":false,\"error\":\"no name\"}";
    } else if (!strcmp(cmd->valuestring, "restart")) {
        sim_restart("control");
    } else if (!strcmp(cmd->valuestring, "panic")) {
        fprintf(stdout, "Guru Meditation Error: Core  0 panic'ed (virtual panel: requested by the control channel)\n");
        fflush(stdout);
        abort();
    } else if (!strcmp(cmd->valuestring, "power_cut")) {
        sim_trace("power_cut", "\"in\":\"control\"");
        _exit(44);
    } else {
        reply = "{\"ok\":false,\"error\":\"unknown cmd\"}";
    }
    cJSON_Delete(request);
    return reply;
}

static void serve(const std::string &name) {
    const int server = socket(AF_UNIX, SOCK_STREAM, 0);
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    addr.sun_path[0] = '\0';  // abstract: no file, no path length limit from SIM_DIR
    strncpy(addr.sun_path + 1, name.c_str(), sizeof(addr.sun_path) - 2);
    const socklen_t len = static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + 1 + name.size());
    if (bind(server, reinterpret_cast<sockaddr *>(&addr), len) || listen(server, 4)) {
        perror("virtual panel: control socket");
        exit(2);
    }
    for (;;) {
        const int client = accept(server, nullptr, nullptr);
        if (client < 0) continue;
        std::thread([client] {
            std::string pending;
            char buf[4096];
            for (;;) {
                const ssize_t got = read(client, buf, sizeof(buf));
                if (got <= 0) break;
                pending.append(buf, static_cast<size_t>(got));
                size_t nl;
                while ((nl = pending.find('\n')) != std::string::npos) {
                    const std::string reply = handle(pending.substr(0, nl)) + "\n";
                    pending.erase(0, nl + 1);
                    if (write(client, reply.data(), reply.size()) < 0) break;
                }
            }
            close(client);
        }).detach();
    }
}

// The board's panic handler prints a backtrace before it resets; this does the same on stderr (stderr.log), with the
// task that crashed. Symbols come from -rdynamic; `addr2line -e build/sim/virtual_panel <addr>` gives the line.
static void on_crash(int sig) {
    char task[32] = "?";
    pthread_getname_np(pthread_self(), task, sizeof task);
    char head[128];
    const int n = snprintf(head, sizeof head, "\nPANIC: signal %d (%s) in task '%s'. Backtrace:\n", sig, strsignal(sig), task);
    if (write(2, head, static_cast<size_t>(n)) < 0) {}
    void *frames[64];
    backtrace_symbols_fd(frames, backtrace(frames, 64), 2);
    signal(sig, SIG_DFL);
    raise(sig);
}

int main() {
#if !defined(__SANITIZE_ADDRESS__) && !defined(__SANITIZE_THREAD__)
    for (int sig : {SIGSEGV, SIGBUS, SIGFPE, SIGILL, SIGABRT}) signal(sig, on_crash);
#endif
    sim_perf_init();
    sim_runtime_init();
    int link = 0;
    if (const char *fd = getenv("SIM_LINK_FD")) link = atoi(fd);
    if (link != 1) dup2(link, 1);  // the firmware's printf goes out on the link, as on UART0
    setvbuf(stdout, nullptr, _IOLBF, 0);
    sim_link_start(link);
    sim_ota_boot();
    sim_hw_init();
    sim_wdt_start();
    const char *control = getenv("SIM_CONTROL");
    const std::string name = control ? control : "tessera-sim-" + std::to_string(getpid());
    fprintf(stderr, "virtual panel: control socket @%s, dir %s\n", name.c_str(), sim_dir());
    xTaskCreatePinnedToCore(main_task, "main", CONFIG_ESP_MAIN_TASK_STACK_SIZE, nullptr, 1, nullptr, 0);
    serve(name);
}
