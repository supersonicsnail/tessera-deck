// The virtual panel's runtime: the parts of ESP-IDF and FreeRTOS that esp/main/main.cpp uses, on a PC.
//
// Clock. esp_timer_get_time(), vTaskDelay(), LVGL's tick and the wall clock (time(), gettimeofday(), settimeofday(),
// wrapped by the linker) all read one panel clock. It runs at real speed, at SIM_SPEED times real speed, or frozen
// and moved only by the control socket ("clock" command), so tests can skip 10 minutes of idle in no time.
//
// Tasks are threads with their own painted stacks (the size the firmware asks for, times SIM_STACK_FACTOR). The task
// watchdog is real: a task that stops calling esp_task_wdt_reset() for CONFIG_ESP_TASK_WDT_TIMEOUT_S restarts the
// panel, as CONFIG_ESP_TASK_WDT_PANIC does on the board.
//
// Storage. NVS, the storage partition (LittleFS) ("/store", remapped by wrapping fopen and friends) and both OTA slots are files in
// SIM_DIR, so they survive a restart. The OTA slots get the bootloader's rollback rules and a real check of the ESP
// image format (magic, chip id, chip revision, checksum, appended SHA-256), so a real tessera.bin installs and a
// broken one is refused, as esp_ota_end() does on the chip.
//
// Exit codes for the supervisor (tests/virtual_panel.py): 42 esp_restart(), 43 task watchdog, 44 power cut.
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>
#include <fcntl.h>
#include <malloc.h>
#include <pthread.h>
#include <linux/perf_event.h>
#include <sys/syscall.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

#include "sim.h"
#include "sim_internal.h"
#include "esp_app_desc.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_random.h"
#include "esp_littlefs.h"
#include "esp_system.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "driver/uart.h"
#include "driver/uart_vfs.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "psa/crypto.h"

// ---------------------------------------------------------------------------------------------------------- settings
static std::string g_dir = ".";
static double g_stack_factor = 2.0;
static double g_wdt_scale = 1.0;
static uint32_t g_reset_reason = ESP_RST_POWERON;
static uint32_t g_chip_rev = 301;  // v3.1; the firmware is built for v3.01 or newer

const char *sim_dir(void) { return g_dir.c_str(); }
uint32_t sim_reset_reason(void) { return g_reset_reason; }

// ------------------------------------------------------------------------------------------------ instruction count
// With SIM_PERF=1, every thread counts the instructions it runs in user space (perf_event_open, one counter per
// thread; pthread_create is wrapped by the linker so LVGL's own draw threads are counted too). sim_instructions() is
// the sum over all threads: a steady measure of drawing work, unlike CPU time. Needs perf events in the container
// (docker --security-opt seccomp=unconfined); without them it stays 0.
namespace {
std::mutex perf_lock;
std::vector<int> perf_fds;
bool perf_wanted() {
    static const bool on = getenv("SIM_PERF") && atoi(getenv("SIM_PERF")) > 0;
    return on;
}
void perf_open_current() {
    if (!perf_wanted()) return;
    perf_event_attr attr{};
    attr.type = PERF_TYPE_HARDWARE;
    attr.size = sizeof(attr);
    attr.config = PERF_COUNT_HW_INSTRUCTIONS;
    attr.exclude_kernel = 1;
    attr.exclude_hv = 1;
    const int fd = static_cast<int>(syscall(SYS_perf_event_open, &attr, 0, -1, -1, 0));
    if (fd < 0) return;
    std::lock_guard<std::mutex> hold(perf_lock);
    perf_fds.push_back(fd);
}
struct PerfStart { void *(*fn)(void *); void *arg; };
void *perf_entry(void *raw) {
    PerfStart start = *static_cast<PerfStart *>(raw);
    delete static_cast<PerfStart *>(raw);
    perf_open_current();
    return start.fn(start.arg);
}
}  // namespace

extern "C" int __real_pthread_create(pthread_t *, const pthread_attr_t *, void *(*)(void *), void *);
extern "C" int __wrap_pthread_create(pthread_t *thread, const pthread_attr_t *attr, void *(*fn)(void *), void *arg) {
    if (!perf_wanted()) return __real_pthread_create(thread, attr, fn, arg);
    auto *start = new PerfStart{fn, arg};
    const int failed = __real_pthread_create(thread, attr, perf_entry, start);
    if (failed) delete start;
    return failed;
}

void sim_perf_init() { perf_open_current(); }

int64_t sim_instructions() {
    std::lock_guard<std::mutex> hold(perf_lock);
    int64_t total = 0;
    for (int fd : perf_fds) {
        uint64_t count = 0;
        if (read(fd, &count, sizeof(count)) == static_cast<ssize_t>(sizeof(count))) total += static_cast<int64_t>(count);
    }
    return total;
}

// ------------------------------------------------------------------------------------------------------------- clock
namespace {
std::mutex clock_lock;
std::condition_variable clock_moved;
using mono = std::chrono::steady_clock;
mono::time_point anchor_real = mono::now();
int64_t anchor_virtual = 0;
double speed = 1.0;
bool frozen = false;
int64_t wall_base_us = 0;  // wall clock = wall_base_us + sim_now_us(); 0 until the host sets it, like the chip (1970)

int64_t now_locked() {
    if (frozen) return anchor_virtual;
    const auto real = std::chrono::duration_cast<std::chrono::microseconds>(mono::now() - anchor_real).count();
    return anchor_virtual + static_cast<int64_t>(static_cast<double>(real) * speed);
}
void reanchor_locked() { anchor_virtual = now_locked(); anchor_real = mono::now(); }
}  // namespace

int64_t sim_now_us(void) { std::lock_guard<std::mutex> hold(clock_lock); return now_locked(); }

void sim_sleep_us(int64_t us) {
    if (us <= 0) { std::this_thread::yield(); return; }
    sim_sleep_until_us(sim_now_us() + us);
}

void sim_sleep_until_us(int64_t target) {
    std::unique_lock<std::mutex> hold(clock_lock);
    for (;;) {
        const int64_t now = now_locked();
        if (now >= target) return;
        if (frozen) {
            clock_moved.wait_for(hold, std::chrono::milliseconds(20));
        } else {
            const double real_us = static_cast<double>(target - now) / speed;
            clock_moved.wait_for(hold, std::chrono::microseconds(std::max<int64_t>(50, std::min<int64_t>(20000, static_cast<int64_t>(real_us)))));
        }
    }
}

void sim_clock_set(double new_speed, int frozen_mode) {
    std::lock_guard<std::mutex> hold(clock_lock);
    reanchor_locked();
    if (new_speed > 0) speed = new_speed;
    if (frozen_mode >= 0) frozen = frozen_mode != 0;
    clock_moved.notify_all();
}

void sim_clock_advance(int64_t us) {
    sim_wdt_jump([us] {  // the test's doing, not a hung task
        std::lock_guard<std::mutex> hold(clock_lock);
        reanchor_locked();
        anchor_virtual += us;
        clock_moved.notify_all();
    });
}

void sim_clock_info(double *out_speed, bool *out_frozen, int64_t *out_wall_base) {
    std::lock_guard<std::mutex> hold(clock_lock);
    *out_speed = speed; *out_frozen = frozen; *out_wall_base = wall_base_us;
}

extern "C" int64_t esp_timer_get_time(void) { return sim_now_us(); }

// Wall clock, through the linker (-Wl,--wrap=...): the firmware sets it from the host's AD_TIME and reads it back.
extern "C" {
time_t __real_time(time_t *);
time_t __wrap_time(time_t *out) {
    int64_t base;
    { std::lock_guard<std::mutex> hold(clock_lock); base = wall_base_us; }
    const time_t now = static_cast<time_t>((base + sim_now_us()) / 1000000);
    if (out) *out = now;
    return now;
}
int __wrap_gettimeofday(struct timeval *tv, void *) {
    int64_t base;
    { std::lock_guard<std::mutex> hold(clock_lock); base = wall_base_us; }
    const int64_t us = base + sim_now_us();
    tv->tv_sec = us / 1000000;
    tv->tv_usec = us % 1000000;
    return 0;
}
int __wrap_settimeofday(const struct timeval *tv, const void *) {
    if (!tv) return 0;
    const int64_t now = sim_now_us();
    std::lock_guard<std::mutex> hold(clock_lock);
    wall_base_us = static_cast<int64_t>(tv->tv_sec) * 1000000 + tv->tv_usec - now;
    return 0;
}
}

// ----------------------------------------------------------------------------------------------- trace and counters
namespace {
std::mutex trace_lock;
FILE *trace_file = nullptr;
std::mutex count_lock;
std::map<std::string, int64_t> counters;
std::mutex fault_lock;
std::map<std::string, int> faults;  // name -> remaining count (-1: every time)
}  // namespace

void sim_trace(const char *event, const char *fmt, ...) {
    char fields[1024] = "";
    if (fmt && *fmt) {
        va_list args;
        va_start(args, fmt);
        vsnprintf(fields, sizeof(fields), fmt, args);
        va_end(args);
    }
    std::lock_guard<std::mutex> hold(trace_lock);
    if (!trace_file) return;
    fprintf(trace_file, "{\"t\":%lld,\"ev\":\"%s\"%s%s}\n", static_cast<long long>(sim_now_us()), event,
            fields[0] ? "," : "", fields);
    fflush(trace_file);
}

void sim_count(const char *name, int64_t add) {
    std::lock_guard<std::mutex> hold(count_lock);
    counters[name] += add;
}

std::map<std::string, int64_t> sim_counters() { std::lock_guard<std::mutex> hold(count_lock); return counters; }
void sim_counters_reset() { std::lock_guard<std::mutex> hold(count_lock); counters.clear(); }

void sim_fault_arm(const std::string &name, int count) {
    std::lock_guard<std::mutex> hold(fault_lock);
    faults[name] = count;
    sim_trace("fault_armed", "\"name\":\"%s\",\"count\":%d", name.c_str(), count);
}

bool sim_fault(const char *name) {
    std::lock_guard<std::mutex> hold(fault_lock);
    auto found = faults.find(name);
    if (found == faults.end() || found->second == 0) return false;
    if (found->second > 0) --found->second;
    sim_trace("fault_fired", "\"name\":\"%s\"", name);
    return true;
}

std::map<std::string, int> sim_faults() { std::lock_guard<std::mutex> hold(fault_lock); return faults; }

// --------------------------------------------------------------------------------------------------------- logging
static std::mutex out_lock;  // one line at a time on the console, as the UART driver does

extern "C" void sim_log(char level, const char *tag, const char *fmt, ...) {
    char text[1024];
    va_list args;
    va_start(args, fmt);
    vsnprintf(text, sizeof(text), fmt, args);
    va_end(args);
    std::lock_guard<std::mutex> hold(out_lock);
    fprintf(stdout, "%c (%lld) %s: %s\n", level, static_cast<long long>(sim_now_us() / 1000), tag, text);
    fflush(stdout);
}

extern "C" const char *esp_err_to_name(esp_err_t code) {
    switch (code) {
    case ESP_OK: return "ESP_OK";
    case ESP_FAIL: return "ESP_FAIL";
    case ESP_ERR_NO_MEM: return "ESP_ERR_NO_MEM";
    case ESP_ERR_INVALID_ARG: return "ESP_ERR_INVALID_ARG";
    case ESP_ERR_INVALID_STATE: return "ESP_ERR_INVALID_STATE";
    case ESP_ERR_INVALID_SIZE: return "ESP_ERR_INVALID_SIZE";
    case ESP_ERR_NOT_FOUND: return "ESP_ERR_NOT_FOUND";
    case ESP_ERR_NOT_SUPPORTED: return "ESP_ERR_NOT_SUPPORTED";
    case ESP_ERR_TIMEOUT: return "ESP_ERR_TIMEOUT";
    case ESP_ERR_NVS_NOT_FOUND: return "ESP_ERR_NVS_NOT_FOUND";
    case ESP_ERR_NVS_NO_FREE_PAGES: return "ESP_ERR_NVS_NO_FREE_PAGES";
    case ESP_ERR_NVS_NEW_VERSION_FOUND: return "ESP_ERR_NVS_NEW_VERSION_FOUND";
    case ESP_ERR_OTA_VALIDATE_FAILED: return "ESP_ERR_OTA_VALIDATE_FAILED";
    default: return "ESP_ERR_UNKNOWN";
    }
}

extern "C" void sim_error_check_failed(esp_err_t rc, const char *file, int line, const char *expr) {
    fprintf(stdout, "ESP_ERROR_CHECK failed: esp_err_t 0x%x (%s) at %s:%d\nexpression: %s\n", rc, esp_err_to_name(rc),
            file, line, expr);
    fflush(stdout);
    fprintf(stderr, "virtual panel: ESP_ERROR_CHECK failed: %s at %s:%d\n", expr, file, line);
    abort();  // a panic: the supervisor restarts it with reset reason "panic"
}

// --------------------------------------------------------------------------------------------------- restart, misc
void sim_restart(const char *reason) {
    sim_trace("restart", "\"reason\":\"%s\"", reason);
    fflush(stdout);
    fflush(stderr);
    _exit(42);
}

extern "C" void esp_restart(void) { sim_restart("esp_restart"); }
extern "C" esp_reset_reason_t esp_reset_reason(void) { return static_cast<esp_reset_reason_t>(g_reset_reason); }

static std::mutex random_lock;
static uint64_t random_state = 0x9e3779b97f4a7c15ULL;
extern "C" uint32_t esp_random(void) {
    std::lock_guard<std::mutex> hold(random_lock);
    random_state ^= random_state << 13;
    random_state ^= random_state >> 7;
    random_state ^= random_state << 17;
    return static_cast<uint32_t>(random_state >> 16);
}

// Heap: PSRAM is 32 MB on the board; the virtual panel reports what is left of that after everything malloc'd.
extern "C" void *heap_caps_malloc(size_t size, uint32_t caps) {
    sim_count((caps & MALLOC_CAP_SPIRAM) ? "heap_psram_allocs" : "heap_allocs", 1);
    return aligned_alloc(64, (size + 63) & ~static_cast<size_t>(63));
}
extern "C" void *heap_caps_calloc(size_t n, size_t size, uint32_t caps) {
    void *p = heap_caps_malloc(n * size, caps);
    if (p) memset(p, 0, n * size);
    return p;
}
extern "C" void *heap_caps_aligned_calloc(size_t, size_t n, size_t size, uint32_t caps) { return heap_caps_calloc(n, size, caps); }
extern "C" void heap_caps_free(void *ptr) { free(ptr); }
extern "C" size_t heap_caps_get_free_size(uint32_t caps) {
    const struct mallinfo2 info = mallinfo2();
    if (caps & MALLOC_CAP_SPIRAM) {
        const size_t psram = 32u * 1024 * 1024;
        return info.uordblks < psram ? psram - info.uordblks : 0;
    }
    return 300 * 1024;  // internal RAM is not modelled; a constant keeps get_info's shape
}
extern "C" void heap_caps_malloc_extmem_enable(size_t) {}

// ----------------------------------------------------------------------------------------------------------- tasks
namespace {
struct TaskInfo {
    std::string name;
    uint32_t requested = 0;
    size_t allocated = 0;
    uint8_t *stack = nullptr;
    int core = 0, priority = 0;
    bool running = true;
};
std::mutex task_lock;
std::vector<TaskInfo *> tasks;
thread_local TaskInfo *current_task = nullptr;
constexpr uint8_t STACK_PAINT = 0xA5;

struct Start { TaskFunction_t fn; void *arg; TaskInfo *info; };
void *task_entry(void *raw) {
    Start start = *static_cast<Start *>(raw);
    delete static_cast<Start *>(raw);
    current_task = start.info;
    pthread_setname_np(pthread_self(), start.info->name.substr(0, 15).c_str());
    start.fn(start.arg);
    sim_log('E', "sim", "task %s returned; FreeRTOS tasks must call vTaskDelete", start.info->name.c_str());
    abort();
}
}  // namespace

extern "C" BaseType_t xTaskCreatePinnedToCore(TaskFunction_t fn, const char *name, uint32_t stack_bytes, void *arg,
                                              UBaseType_t priority, TaskHandle_t *out, BaseType_t core) {
    auto *info = new TaskInfo;
    info->name = name ? name : "task";
    info->requested = stack_bytes;
    info->core = core;
    info->priority = static_cast<int>(priority);
    const size_t page = static_cast<size_t>(sysconf(_SC_PAGESIZE));
    size_t size = static_cast<size_t>(static_cast<double>(stack_bytes) * g_stack_factor);
    size = std::max<size_t>(size, 16384);
    size = (size + page - 1) / page * page;
    info->allocated = size;
    info->stack = static_cast<uint8_t *>(aligned_alloc(page, size));
    memset(info->stack, STACK_PAINT, size);
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstack(&attr, info->stack, size);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    pthread_t thread;
    auto *start = new Start{fn, arg, info};
    const int failed = pthread_create(&thread, &attr, task_entry, start);
    pthread_attr_destroy(&attr);
    if (failed) { delete start; return pdFAIL; }
    { std::lock_guard<std::mutex> hold(task_lock); tasks.push_back(info); }
    sim_trace("task_create", "\"name\":\"%s\",\"stack\":%u,\"prio\":%u,\"core\":%d", info->name.c_str(), stack_bytes,
              static_cast<unsigned>(priority), static_cast<int>(core));
    if (out) *out = info;
    return pdPASS;
}

extern "C" void vTaskDelete(TaskHandle_t task) {
    if (task && task != current_task) { sim_log('E', "sim", "vTaskDelete of another task is not modelled"); return; }
    if (current_task) current_task->running = false;
    sim_wdt_remove_current();
    pthread_exit(nullptr);
}

extern "C" void vTaskDelay(TickType_t ticks) { sim_sleep_us(static_cast<int64_t>(ticks) * 1000000 / CONFIG_FREERTOS_HZ); }
extern "C" TickType_t xTaskGetTickCount(void) { return static_cast<TickType_t>(sim_now_us() * CONFIG_FREERTOS_HZ / 1000000); }

std::vector<SimTaskStack> sim_task_stacks() {
    std::vector<SimTaskStack> out;
    std::lock_guard<std::mutex> hold(task_lock);
    for (auto *info : tasks) {
        size_t untouched = 0;
        while (untouched < info->allocated && info->stack[untouched] == STACK_PAINT) ++untouched;
        out.push_back({info->name, info->requested, info->allocated, info->allocated - untouched, info->core,
                       info->priority, info->running});
    }
    return out;
}

// FreeRTOS mutexes, and binary and counting semaphores. Timeouts count in panel time.
struct sim_mutex {
    std::recursive_timed_mutex m;
    bool recursive = false;
    bool binary = false;  // a binary or counting semaphore: `given` (at most `most`) under `lock`, waited for on `changed`
    unsigned given = 0, most = 1;
    std::mutex lock;
    std::condition_variable changed;
};
extern "C" SemaphoreHandle_t xSemaphoreCreateMutex(void) { return new sim_mutex; }
extern "C" SemaphoreHandle_t xSemaphoreCreateRecursiveMutex(void) { auto *m = new sim_mutex; m->recursive = true; return m; }
extern "C" SemaphoreHandle_t xSemaphoreCreateBinary(void) { auto *m = new sim_mutex; m->binary = true; return m; }
extern "C" SemaphoreHandle_t xSemaphoreCreateCounting(UBaseType_t most, UBaseType_t initial) {
    auto *m = new sim_mutex;
    m->binary = true;
    m->most = static_cast<unsigned>(most);
    m->given = static_cast<unsigned>(initial);
    return m;
}
extern "C" void vSemaphoreDelete(SemaphoreHandle_t sem) { delete sem; }
static BaseType_t give_binary(SemaphoreHandle_t sem) {
    std::lock_guard<std::mutex> hold(sem->lock);
    if (sem->given >= sem->most) return pdFALSE;
    ++sem->given;
    sem->changed.notify_all();
    return pdTRUE;
}
static BaseType_t take_binary(SemaphoreHandle_t sem, TickType_t ticks) {
    const bool forever = ticks == portMAX_DELAY;
    const int64_t until = forever ? 0 : sim_now_us() + static_cast<int64_t>(ticks) * 1000000 / CONFIG_FREERTOS_HZ;
    std::unique_lock<std::mutex> hold(sem->lock);
    for (;;) {
        if (sem->given) { --sem->given; return pdTRUE; }
        if (!forever && sim_now_us() >= until) return pdFALSE;
        sem->changed.wait_for(hold, std::chrono::milliseconds(1));  // panel time may run fast, slow or frozen
    }
}
extern "C" BaseType_t xSemaphoreGiveFromISR(SemaphoreHandle_t sem, BaseType_t *woken) {
    if (woken) *woken = pdFALSE;
    return give_binary(sem);
}
static BaseType_t take(SemaphoreHandle_t mutex, TickType_t ticks) {
    if (mutex->binary) return take_binary(mutex, ticks);
    if (ticks == portMAX_DELAY) { mutex->m.lock(); return pdTRUE; }
    const int64_t until = sim_now_us() + static_cast<int64_t>(ticks) * 1000000 / CONFIG_FREERTOS_HZ;
    do {
        if (mutex->m.try_lock_for(std::chrono::milliseconds(1))) return pdTRUE;
    } while (sim_now_us() < until);
    return pdFALSE;
}
extern "C" BaseType_t xSemaphoreTake(SemaphoreHandle_t mutex, TickType_t ticks) { return take(mutex, ticks); }
extern "C" BaseType_t xSemaphoreGive(SemaphoreHandle_t mutex) {
    if (mutex->binary) return give_binary(mutex);
    mutex->m.unlock();
    return pdTRUE;
}
extern "C" BaseType_t xSemaphoreTakeRecursive(SemaphoreHandle_t mutex, TickType_t ticks) { return take(mutex, ticks); }
extern "C" BaseType_t xSemaphoreGiveRecursive(SemaphoreHandle_t mutex) { mutex->m.unlock(); return pdTRUE; }

// ------------------------------------------------------------------------------------------------- task watchdog
namespace {
std::mutex wdt_lock;
std::map<std::string, int64_t> wdt_last;  // task name -> panel time of its last reset
}  // namespace

static std::string current_name() { return current_task ? current_task->name : std::string("main"); }

extern "C" esp_err_t esp_task_wdt_add(TaskHandle_t) {
    std::lock_guard<std::mutex> hold(wdt_lock);
    wdt_last[current_name()] = sim_now_us();
    sim_trace("wdt_add", "\"task\":\"%s\"", current_name().c_str());
    return ESP_OK;
}
extern "C" esp_err_t esp_task_wdt_reset(void) {
    // Block only this task, leaving the watchdog free to observe the missed deadline.
    if (sim_fault(("hang:" + current_name()).c_str())) {
        for (;;) std::this_thread::sleep_for(std::chrono::seconds(1));
    }
    std::lock_guard<std::mutex> hold(wdt_lock);
    auto found = wdt_last.find(current_name());
    if (found == wdt_last.end()) return ESP_ERR_NOT_FOUND;
    found->second = sim_now_us();
    return ESP_OK;
}
void sim_wdt_remove_current() { std::lock_guard<std::mutex> hold(wdt_lock); wdt_last.erase(current_name()); }
// Moves the clock and forgives every task in one step: between the two, the watchdog would see them all late.
void sim_wdt_jump(const std::function<void()> &move) {
    std::lock_guard<std::mutex> hold(wdt_lock);
    move();
    const int64_t now = sim_now_us();
    for (auto &entry : wdt_last) entry.second = now;
}

void sim_wdt_start() {
    std::thread([] {
        const int64_t limit = static_cast<int64_t>(CONFIG_ESP_TASK_WDT_TIMEOUT_S * 1000000.0 * g_wdt_scale);
        for (;;) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            std::string late;
            {
                std::lock_guard<std::mutex> hold(wdt_lock);
                const int64_t now = sim_now_us();
                for (auto &entry : wdt_last) if (now - entry.second > limit) late = entry.first;
            }
            if (late.empty()) continue;
            {
                std::lock_guard<std::mutex> hold(out_lock);
                fprintf(stdout, "E (%lld) task_wdt: Task watchdog got triggered. The following tasks/users did not reset the watchdog in time:\n"
                        "E (%lld) task_wdt:  - %s\n", static_cast<long long>(sim_now_us() / 1000),
                        static_cast<long long>(sim_now_us() / 1000), late.c_str());
                fflush(stdout);
            }
            fprintf(stderr, "virtual panel: task watchdog: %s\n", late.c_str());
            sim_trace("task_wdt", "\"task\":\"%s\"", late.c_str());
#if CONFIG_ESP_TASK_WDT_PANIC
            fflush(stderr);
            _exit(43);
#endif
        }
    }).detach();
}

// ------------------------------------------------------------------------------------------------------- UART link
namespace {
std::mutex rx_lock;
std::condition_variable rx_ready;
std::deque<uint8_t> rx;
size_t rx_capacity = 0;  // 0 until uart_driver_install
int link_fd = -1;
}  // namespace

void sim_link_start(int fd) {
    link_fd = fd;
    std::thread([] {
        uint8_t buffer[4096];
        for (;;) {
            const ssize_t got = read(link_fd, buffer, sizeof(buffer));
            if (got <= 0) { fprintf(stderr, "virtual panel: link closed\n"); _exit(0); }
            std::lock_guard<std::mutex> hold(rx_lock);
            size_t dropped = 0;
            for (ssize_t i = 0; i < got; ++i) {
                if (rx_capacity && rx.size() >= rx_capacity) { ++dropped; continue; }
                if (!rx_capacity) { ++dropped; continue; }  // the driver is not installed yet: the FIFO overflows
                rx.push_back(buffer[i]);
            }
            if (dropped) sim_count("uart_rx_dropped", static_cast<int64_t>(dropped));
            sim_count("uart_rx_bytes", got);
            rx_ready.notify_all();
        }
    }).detach();
}

extern "C" esp_err_t uart_driver_install(uart_port_t port, int rx_buffer_size, int tx_buffer_size, int, QueueHandle_t *, int) {
    std::lock_guard<std::mutex> hold(rx_lock);
    rx_capacity = static_cast<size_t>(rx_buffer_size);
    sim_trace("uart_install", "\"port\":%d,\"rx\":%d,\"tx\":%d,\"baud\":%d", port, rx_buffer_size, tx_buffer_size,
              CONFIG_ESP_CONSOLE_UART_BAUDRATE);
    return ESP_OK;
}
extern "C" void uart_vfs_dev_use_driver(int) {}
extern "C" esp_err_t uart_get_buffered_data_len(uart_port_t, size_t *size) {
    std::lock_guard<std::mutex> hold(rx_lock);
    *size = rx.size();
    return ESP_OK;
}
extern "C" int uart_read_bytes(uart_port_t, void *buf, uint32_t length, TickType_t ticks) {
    const int64_t until = sim_now_us() + static_cast<int64_t>(ticks) * 1000000 / CONFIG_FREERTOS_HZ;
    std::unique_lock<std::mutex> hold(rx_lock);
    while (rx.size() < length && sim_now_us() < until) rx_ready.wait_for(hold, std::chrono::milliseconds(2));
    const size_t n = std::min<size_t>(length, rx.size());
    auto *out = static_cast<uint8_t *>(buf);
    for (size_t i = 0; i < n; ++i) { out[i] = rx.front(); rx.pop_front(); }
    return static_cast<int>(n);
}
extern "C" int uart_write_bytes(uart_port_t, const void *src, size_t size) {
    const size_t n = fwrite(src, 1, size, stdout);
    fflush(stdout);
    return static_cast<int>(n);
}

// ------------------------------------------------------------------------------------------------------------- NVS
namespace {
std::mutex nvs_lock;
// u8 values as a number, blobs (Wi-Fi and paired devices, link_store.c) as "b:" and hex
std::map<std::string, std::map<std::string, std::string>> nvs;
std::map<nvs_handle_t, std::pair<std::string, bool>> nvs_handles;
nvs_handle_t nvs_next = 1;
bool nvs_ready = false;
std::string nvs_path() { return g_dir + "/nvs.txt"; }
void nvs_save_locked() {
    std::ofstream file(nvs_path(), std::ios::trunc);
    for (auto &space : nvs) for (auto &kv : space.second) file << space.first << '\t' << kv.first << '\t' << kv.second << '\n';
}
}  // namespace

extern "C" esp_err_t nvs_flash_init(void) {
    if (sim_fault("nvs_no_free_pages")) return ESP_ERR_NVS_NO_FREE_PAGES;
    std::lock_guard<std::mutex> hold(nvs_lock);
    nvs.clear();
    std::ifstream file(nvs_path());
    std::string space, key, value;
    while (file >> space >> key >> value) nvs[space][key] = value;
    nvs_ready = true;
    return ESP_OK;
}
extern "C" esp_err_t nvs_flash_erase(void) {
    std::lock_guard<std::mutex> hold(nvs_lock);
    nvs.clear();
    nvs_save_locked();
    sim_trace("nvs_erase", "");
    return ESP_OK;
}
extern "C" esp_err_t nvs_open(const char *name_space, nvs_open_mode_t mode, nvs_handle_t *out) {
    std::lock_guard<std::mutex> hold(nvs_lock);
    if (!nvs_ready) return ESP_ERR_INVALID_STATE;
    if (mode == NVS_READONLY && !nvs.count(name_space)) return ESP_ERR_NVS_NOT_FOUND;
    *out = nvs_next++;
    nvs_handles[*out] = {name_space, mode == NVS_READWRITE};
    return ESP_OK;
}
extern "C" void nvs_close(nvs_handle_t handle) { std::lock_guard<std::mutex> hold(nvs_lock); nvs_handles.erase(handle); }
extern "C" esp_err_t nvs_get_u8(nvs_handle_t handle, const char *key, uint8_t *out) {
    std::lock_guard<std::mutex> hold(nvs_lock);
    auto h = nvs_handles.find(handle);
    if (h == nvs_handles.end()) return ESP_ERR_INVALID_ARG;
    auto &space = nvs[h->second.first];
    auto found = space.find(key);
    if (found == space.end()) return ESP_ERR_NVS_NOT_FOUND;
    if (found->second.rfind("b:", 0) == 0) return ESP_ERR_NVS_TYPE_MISMATCH;
    *out = static_cast<uint8_t>(atoi(found->second.c_str()));
    return ESP_OK;
}
extern "C" esp_err_t nvs_set_u8(nvs_handle_t handle, const char *key, uint8_t value) {
    std::lock_guard<std::mutex> hold(nvs_lock);
    auto h = nvs_handles.find(handle);
    if (h == nvs_handles.end() || !h->second.second) return ESP_ERR_INVALID_ARG;
    nvs[h->second.first][key] = std::to_string(value);
    nvs_save_locked();
    sim_count("nvs_writes", 1);  // flash wear: the firmware rate-limits these
    sim_trace("nvs_set", "\"ns\":\"%s\",\"key\":\"%s\",\"value\":%u", h->second.first.c_str(), key, value);
    return ESP_OK;
}
extern "C" esp_err_t nvs_get_i16(nvs_handle_t handle, const char *key, int16_t *out) {
    std::lock_guard<std::mutex> hold(nvs_lock);
    auto h = nvs_handles.find(handle);
    if (h == nvs_handles.end()) return ESP_ERR_INVALID_ARG;
    auto &space = nvs[h->second.first];
    auto found = space.find(key);
    if (found == space.end()) return ESP_ERR_NVS_NOT_FOUND;
    if (found->second.rfind("b:", 0) == 0) return ESP_ERR_NVS_TYPE_MISMATCH;
    *out = static_cast<int16_t>(atoi(found->second.c_str()));
    return ESP_OK;
}
extern "C" esp_err_t nvs_set_i16(nvs_handle_t handle, const char *key, int16_t value) {
    std::lock_guard<std::mutex> hold(nvs_lock);
    auto h = nvs_handles.find(handle);
    if (h == nvs_handles.end() || !h->second.second) return ESP_ERR_INVALID_ARG;
    nvs[h->second.first][key] = std::to_string(value);
    nvs_save_locked();
    sim_count("nvs_writes", 1);
    sim_trace("nvs_set", "\"ns\":\"%s\",\"key\":\"%s\",\"value\":%d", h->second.first.c_str(), key, value);
    return ESP_OK;
}
extern "C" esp_err_t nvs_erase_key(nvs_handle_t handle, const char *key) {
    std::lock_guard<std::mutex> hold(nvs_lock);
    auto h = nvs_handles.find(handle);
    if (h == nvs_handles.end() || !h->second.second) return ESP_ERR_INVALID_ARG;
    if (!nvs[h->second.first].erase(key)) return ESP_ERR_NVS_NOT_FOUND;
    nvs_save_locked();
    sim_count("nvs_writes", 1);
    return ESP_OK;
}
extern "C" esp_err_t nvs_get_blob(nvs_handle_t handle, const char *key, void *out, size_t *length) {
    std::lock_guard<std::mutex> hold(nvs_lock);
    auto h = nvs_handles.find(handle);
    if (h == nvs_handles.end()) return ESP_ERR_INVALID_ARG;
    auto &space = nvs[h->second.first];
    auto found = space.find(key);
    if (found == space.end()) return ESP_ERR_NVS_NOT_FOUND;
    if (found->second.rfind("b:", 0) != 0) return ESP_ERR_NVS_TYPE_MISMATCH;
    const size_t size = (found->second.size() - 2) / 2;
    if (!out) { *length = size; return ESP_OK; }
    if (*length < size) return ESP_ERR_NVS_INVALID_LENGTH;
    for (size_t i = 0; i < size; ++i)
        static_cast<uint8_t *>(out)[i] = static_cast<uint8_t>(std::stoi(found->second.substr(2 + 2 * i, 2), nullptr, 16));
    *length = size;
    return ESP_OK;
}
extern "C" esp_err_t nvs_set_blob(nvs_handle_t handle, const char *key, const void *value, size_t length) {
    std::lock_guard<std::mutex> hold(nvs_lock);
    auto h = nvs_handles.find(handle);
    if (h == nvs_handles.end() || !h->second.second) return ESP_ERR_INVALID_ARG;
    if (sim_fault("nvs_write_fail")) return ESP_FAIL;
    std::string text = "b:";
    char hex[3];
    for (size_t i = 0; i < length; ++i) { snprintf(hex, sizeof(hex), "%02x", static_cast<const uint8_t *>(value)[i]); text += hex; }
    if (!length) text += "-";  // the file reader splits on spaces: an empty blob is one dash
    nvs[h->second.first][key] = text;
    nvs_save_locked();
    sim_count("nvs_writes", 1);
    sim_trace("nvs_set", "\"ns\":\"%s\",\"key\":\"%s\",\"blob\":%zu", h->second.first.c_str(), key, length);
    return ESP_OK;
}
extern "C" esp_err_t nvs_commit(nvs_handle_t) { return ESP_OK; }

// --------------------------------------------------------------------------- the storage partition (LittleFS), mounted at /store
namespace {
std::string store_base;  // "" until mounted
size_t store_max_files = 4;
std::mutex files_lock;
std::set<FILE *> store_files;
std::string store_dir() { return g_dir + "/store"; }
bool is_store_path(const char *path) { return path && !strncmp(path, "/store", 6) && (path[6] == '/' || !path[6]); }
std::string remap(const char *path) { return is_store_path(path) ? store_dir() + (path + 6) : std::string(path ? path : ""); }
}  // namespace

extern "C" esp_err_t esp_vfs_littlefs_register(const esp_vfs_littlefs_conf_t *conf) {
    const std::string marker = store_dir() + "/.formatted";
    mkdir(store_dir().c_str(), 0755);
    const bool formatted = access(marker.c_str(), F_OK) == 0 && !sim_fault("store_mount_fail");
    if (!formatted) {
        if (!conf->format_if_mount_failed) { sim_trace("store_mount", "\"ok\":false"); return ESP_FAIL; }
        // Formatting the partition with LittleFS takes well under a second on the chip; SIM_FORMAT_MS models it.
        const char *format_ms = getenv("SIM_FORMAT_MS");
        sim_trace("store_format", "\"ms\":%s", format_ms ? format_ms : "500");
        sim_sleep_us(static_cast<int64_t>(format_ms ? atol(format_ms) : 500) * 1000);
        FILE *mark = fopen(marker.c_str(), "w");
        if (mark) fclose(mark);
    }
    store_base = conf->base_path;
    sim_trace("store_mount", "\"ok\":true,\"base\":\"%s\",\"label\":\"%s\"", conf->base_path, conf->partition_label);
    return ESP_OK;
}

// The file functions, through the linker. Paths under /store go to SIM_DIR/store while the partition is mounted.
extern "C" {
FILE *__real_fopen(const char *, const char *);
int __real_fclose(FILE *);
size_t __real_fwrite(const void *, size_t, size_t, FILE *);
int __real_rename(const char *, const char *);
int __real_unlink(const char *);
int __real_remove(const char *);
int __real_stat(const char *, struct stat *);

FILE *__wrap_fopen(const char *path, const char *mode) {
    if (!is_store_path(path)) return __real_fopen(path, mode);
    if (store_base.empty()) { errno = ENOENT; return nullptr; }
    std::lock_guard<std::mutex> hold(files_lock);
    if (store_files.size() >= store_max_files) { errno = ENFILE; sim_count("store_too_many_files", 1); return nullptr; }
    FILE *file = __real_fopen(remap(path).c_str(), mode);
    if (file) store_files.insert(file);
    if (file && strchr(mode, 'w')) sim_trace("store_open_write", "\"path\":\"%s\"", path);
    return file;
}
int __wrap_fclose(FILE *file) {
    { std::lock_guard<std::mutex> hold(files_lock); store_files.erase(file); }
    return __real_fclose(file);
}
size_t __wrap_fwrite(const void *data, size_t size, size_t count, FILE *file) {
    bool store;
    { std::lock_guard<std::mutex> hold(files_lock); store = store_files.count(file) != 0; }
    if (!store) return __real_fwrite(data, size, count, file);
    if (sim_fault("store_full")) { errno = ENOSPC; return 0; }
    if (sim_fault("power_cut_in_write")) {  // half the data reaches flash, then the power goes
        __real_fwrite(data, size, count / 2, file);
        fflush(file);
        sim_trace("power_cut", "\"in\":\"fwrite\"");
        _exit(44);
    }
    sim_count("store_bytes_written", static_cast<int64_t>(size * count));
    return __real_fwrite(data, size, count, file);
}
int __wrap_rename(const char *from, const char *to) {
    if (is_store_path(from) && store_base.empty()) { errno = ENOENT; return -1; }
    return __real_rename(remap(from).c_str(), remap(to).c_str());
}
int __wrap_unlink(const char *path) {
    if (is_store_path(path) && store_base.empty()) { errno = ENOENT; return -1; }
    return __real_unlink(remap(path).c_str());
}
int __wrap_remove(const char *path) { return __real_remove(remap(path).c_str()); }
int __wrap_stat(const char *path, struct stat *info) { return __real_stat(remap(path).c_str(), info); }
}

// ------------------------------------------------------------------------------------------------------- OTA slots
namespace {
struct Slot { esp_partition_t part; };
Slot slots[2];
int running_slot = 0;
std::mutex ota_lock;
FILE *ota_file = nullptr;
size_t ota_written = 0;
int ota_slot = -1;
esp_app_desc_t app_desc;

std::string slot_path(int slot) { return g_dir + "/ota_" + std::to_string(slot) + ".bin"; }

uint32_t parse_size(const std::string &text) {
    std::string t = text;
    while (!t.empty() && isspace(static_cast<unsigned char>(t.back()))) t.pop_back();
    while (!t.empty() && isspace(static_cast<unsigned char>(t.front()))) t.erase(t.begin());
    if (t.empty()) return 0;
    uint32_t mult = 1;
    if (t.back() == 'M' || t.back() == 'm') { mult = 1024 * 1024; t.pop_back(); }
    else if (t.back() == 'K' || t.back() == 'k') { mult = 1024; t.pop_back(); }
    return static_cast<uint32_t>(strtoul(t.c_str(), nullptr, 0)) * mult;
}

struct OtaData { int boot = 0; std::string state = "valid"; int prev = 0; };
OtaData ota_read() {
    OtaData data;
    std::ifstream file(g_dir + "/otadata.txt");
    std::string key, value;
    while (file >> key >> value) {
        if (key == "boot") data.boot = atoi(value.c_str());
        else if (key == "state") data.state = value;
        else if (key == "prev") data.prev = atoi(value.c_str());
    }
    return data;
}
void ota_write(const OtaData &data) {
    std::ofstream file(g_dir + "/otadata.txt", std::ios::trunc);
    file << "boot " << data.boot << "\nstate " << data.state << "\nprev " << data.prev << "\n";
}

// The checks esp_ota_end() / esp_image_verify() make on an app image for this chip.
std::string verify_image(const std::vector<uint8_t> &image, esp_app_desc_t *desc) {
    if (image.size() < 24 + 8) return "too short";
    if (image[0] != 0xE9) return "bad magic";
    const uint16_t chip_id = static_cast<uint16_t>(image[12] | image[13] << 8);
    if (chip_id != 18) return "not an ESP32-P4 image (chip id " + std::to_string(chip_id) + ")";
    const uint16_t min_rev = static_cast<uint16_t>(image[15] | image[16] << 8);
    const uint16_t max_rev = static_cast<uint16_t>(image[17] | image[18] << 8);
    if (g_chip_rev < min_rev || (max_rev != 0xFFFF && g_chip_rev > max_rev))
        return "chip revision v" + std::to_string(g_chip_rev / 100) + "." + std::to_string(g_chip_rev % 100) +
               " outside the image's range";
    const int segments = image[1];
    size_t at = 24;
    uint8_t checksum = 0xEF;
    for (int s = 0; s < segments; ++s) {
        if (at + 8 > image.size()) return "segment header past the end";
        const uint32_t length = image[at + 4] | image[at + 5] << 8 | image[at + 6] << 16 | static_cast<uint32_t>(image[at + 7]) << 24;
        at += 8;
        if (at + length > image.size()) return "segment past the end";
        if (s == 0 && desc && length >= sizeof(esp_app_desc_t)) memcpy(desc, image.data() + at, sizeof(esp_app_desc_t));
        for (uint32_t i = 0; i < length; ++i) checksum ^= image[at + i];
        at += length;
    }
    const size_t padded = (at + 1 + 15) / 16 * 16;  // the checksum byte ends a 16-byte block
    if (padded > image.size()) return "missing checksum";
    if (image[padded - 1] != checksum) return "checksum mismatch";
    if (image[23]) {  // hash_appended
        if (padded + 32 > image.size()) return "missing SHA-256";
        psa_hash_operation_t op = PSA_HASH_OPERATION_INIT;
        uint8_t digest[32];
        size_t length = 0;
        psa_hash_setup(&op, PSA_ALG_SHA_256);
        psa_hash_update(&op, image.data(), padded);
        psa_hash_finish(&op, digest, sizeof(digest), &length);
        if (memcmp(digest, image.data() + padded, 32)) return "SHA-256 mismatch";
    }
    if (desc && desc->magic_word != 0xABCD5432) return "no app description";
    return "";
}
}  // namespace

void sim_ota_boot() {
    // Partition table: esp/partitions.csv, as the firmware is built with. SIM_PARTITIONS in the environment says where it is
    // when the panel runs in another checkout than the one it was built in, as in CI.
    const char *moved = getenv("SIM_PARTITIONS");
    const char *partitions = moved ? moved : SIM_PARTITIONS;
    std::ifstream table(partitions);
    std::string line;
    uint32_t next = 0xb000;
    int found = 0;
    while (std::getline(table, line)) {
        if (line.empty() || line[0] == '#') continue;
        std::vector<std::string> cols;
        std::stringstream row(line);
        std::string col;
        while (std::getline(row, col, ',')) cols.push_back(col);
        if (cols.size() < 5) continue;
        auto trim = [](std::string s) {
            while (!s.empty() && isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
            while (!s.empty() && isspace(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
            return s;
        };
        const std::string name = trim(cols[0]);
        uint32_t offset = parse_size(cols[3]);
        const uint32_t size = parse_size(cols[4]);
        if (!offset) offset = trim(cols[1]) == "app" ? (next + 0xFFFF) & ~0xFFFFu : next;
        next = offset + size;
        if (name == "ota_0" || name == "ota_1") {
            Slot &slot = slots[name == "ota_1"];
            slot.part.type = 0;
            slot.part.subtype = 0x10 + (name == "ota_1");
            slot.part.address = offset;
            slot.part.size = size;
            snprintf(slot.part.label, sizeof(slot.part.label), "%s", name.c_str());
            ++found;
        }
    }
    if (found != 2) { fprintf(stderr, "virtual panel: %s has no ota_0/ota_1\n", partitions); exit(2); }

    // The bootloader's rollback rules (CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE).
    OtaData data = ota_read();
    if (data.state == "new") {
        data.state = "pending";
        sim_trace("bootloader", "\"boot\":%d,\"state\":\"pending_verify\"", data.boot);
    } else if (data.state == "pending") {
        sim_trace("bootloader", "\"rollback_from\":%d,\"to\":%d", data.boot, data.prev);
        fprintf(stderr, "virtual panel: the bootloader rolls back from ota_%d to ota_%d\n", data.boot, data.prev);
        data.boot = data.prev;
        data.state = "valid";
    }
    ota_write(data);
    running_slot = data.boot;

    memset(&app_desc, 0, sizeof(app_desc));
    app_desc.magic_word = 0xABCD5432;
    snprintf(app_desc.version, sizeof(app_desc.version), "%s", SIM_FW_VERSION);
    snprintf(app_desc.project_name, sizeof(app_desc.project_name), "tessera");
    snprintf(app_desc.idf_ver, sizeof(app_desc.idf_ver), "virtual-panel");
    std::ifstream image_file(slot_path(running_slot), std::ios::binary);
    if (image_file) {  // a firmware installed over the link: report its version, as the board would
        std::vector<uint8_t> image((std::istreambuf_iterator<char>(image_file)), std::istreambuf_iterator<char>());
        esp_app_desc_t desc{};
        if (verify_image(image, &desc).empty()) app_desc = desc;
    }
    sim_trace("boot", "\"slot\":%d,\"version\":\"%s\",\"reset\":%u", running_slot, app_desc.version, g_reset_reason);
}

extern "C" const esp_app_desc_t *esp_app_get_description(void) { return &app_desc; }

extern "C" const esp_partition_t *esp_ota_get_next_update_partition(const esp_partition_t *) {
    return &slots[1 - running_slot].part;
}
extern "C" esp_err_t esp_ota_begin(const esp_partition_t *partition, size_t, esp_ota_handle_t *out) {
    std::lock_guard<std::mutex> hold(ota_lock);
    if (partition != &slots[1 - running_slot].part) return ESP_ERR_INVALID_ARG;
    if (sim_fault("ota_begin_fail")) return ESP_FAIL;
    if (ota_file) fclose(ota_file);
    const int slot = 1 - running_slot;
    ota_file = fopen((slot_path(slot) + ".part").c_str(), "wb");
    if (!ota_file) return ESP_FAIL;
    ota_written = 0;
    ota_slot = slot;
    *out = 1;
    sim_trace("ota_begin", "\"slot\":%d", slot);
    return ESP_OK;
}
extern "C" esp_err_t esp_ota_write(esp_ota_handle_t, const void *data, size_t size) {
    std::lock_guard<std::mutex> hold(ota_lock);
    if (!ota_file) return ESP_ERR_INVALID_STATE;
    if (sim_fault("ota_write_fail")) return ESP_FAIL;
    if (ota_written + size > slots[ota_slot].part.size) return ESP_ERR_INVALID_SIZE;
    if (fwrite(data, 1, size, ota_file) != size) return ESP_FAIL;
    ota_written += size;
    sim_count("ota_bytes_written", static_cast<int64_t>(size));
    return ESP_OK;
}
extern "C" esp_err_t esp_ota_abort(esp_ota_handle_t) {
    std::lock_guard<std::mutex> hold(ota_lock);
    if (ota_file) { fclose(ota_file); ota_file = nullptr; unlink((slot_path(ota_slot) + ".part").c_str()); }
    sim_trace("ota_abort", "");
    return ESP_OK;
}
extern "C" esp_err_t esp_ota_end(esp_ota_handle_t) {
    std::lock_guard<std::mutex> hold(ota_lock);
    if (!ota_file) return ESP_ERR_INVALID_STATE;
    fclose(ota_file);
    ota_file = nullptr;
    const std::string part = slot_path(ota_slot) + ".part";
    std::ifstream file(part, std::ios::binary);
    std::vector<uint8_t> image((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    esp_app_desc_t desc{};
    const std::string problem = verify_image(image, &desc);
    if (!problem.empty()) {
        sim_trace("ota_end", "\"ok\":false,\"why\":\"%s\"", problem.c_str());
        sim_log('E', "esp_image", "image at slot %d is invalid: %s", ota_slot, problem.c_str());
        unlink(part.c_str());
        return ESP_ERR_OTA_VALIDATE_FAILED;
    }
    rename(part.c_str(), slot_path(ota_slot).c_str());
    sim_trace("ota_end", "\"ok\":true,\"version\":\"%s\",\"bytes\":%zu", desc.version, image.size());
    return ESP_OK;
}
extern "C" esp_err_t esp_ota_set_boot_partition(const esp_partition_t *partition) {
    const int slot = partition == &slots[1].part ? 1 : 0;
    if (access(slot_path(slot).c_str(), F_OK) != 0) return ESP_ERR_OTA_VALIDATE_FAILED;
    OtaData data = ota_read();
    data.prev = running_slot;
    data.boot = slot;
    data.state = "new";
    ota_write(data);
    sim_trace("ota_set_boot", "\"slot\":%d", slot);
    return ESP_OK;
}
extern "C" esp_err_t esp_ota_mark_app_valid_cancel_rollback(void) {
    OtaData data = ota_read();
    if (data.state == "pending") {
        data.state = "valid";
        ota_write(data);
        sim_trace("ota_confirmed", "\"slot\":%d", data.boot);
    }
    return ESP_OK;
}

extern "C" const esp_partition_t *esp_ota_get_running_partition(void) {
    return &slots[running_slot].part;
}
/* The running slot only, as main.cpp asks: "pending" is a booted update not confirmed yet. */
extern "C" esp_err_t esp_ota_get_state_partition(const esp_partition_t *partition, esp_ota_img_states_t *ota_state) {
    if (!partition || !ota_state) return ESP_ERR_INVALID_ARG;
    if (partition != &slots[running_slot].part) return ESP_ERR_NOT_FOUND;
    const std::string state = ota_read().state;
    *ota_state = state == "pending" ? ESP_OTA_IMG_PENDING_VERIFY : state == "new" ? ESP_OTA_IMG_NEW : ESP_OTA_IMG_VALID;
    return ESP_OK;
}

std::string sim_ota_state() {
    OtaData data = ota_read();
    char text[160];
    snprintf(text, sizeof(text), "{\"running\":%d,\"boot\":%d,\"state\":\"%s\",\"version\":\"%s\"}", running_slot,
             data.boot, data.state.c_str(), app_desc.version);
    return text;
}

// ---------------------------------------------------------------------------------------------------------- SHA-256
namespace {
const uint32_t K[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98,
    0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786,
    0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8,
    0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
    0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819,
    0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a,
    0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7,
    0xc67178f2};
inline uint32_t rotr(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }
void sha_block(uint32_t *h, const uint8_t *p) {
    uint32_t w[64];
    for (int i = 0; i < 16; ++i) w[i] = static_cast<uint32_t>(p[4 * i]) << 24 | p[4 * i + 1] << 16 | p[4 * i + 2] << 8 | p[4 * i + 3];
    for (int i = 16; i < 64; ++i) {
        const uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
        const uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
    for (int i = 0; i < 64; ++i) {
        const uint32_t t1 = hh + (rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25)) + ((e & f) ^ (~e & g)) + K[i] + w[i];
        const uint32_t t2 = (rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
        hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
}
}  // namespace

extern "C" psa_status_t psa_hash_setup(psa_hash_operation_t *op, psa_algorithm_t alg) {
    if (alg != PSA_ALG_SHA_256) return PSA_ERROR_BAD_STATE;
    static const uint32_t init[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    memcpy(op->state, init, sizeof(init));
    op->bits = 0;
    op->used = 0;
    op->active = 1;
    return PSA_SUCCESS;
}
extern "C" psa_status_t psa_hash_update(psa_hash_operation_t *op, const uint8_t *input, size_t length) {
    if (!op->active) return PSA_ERROR_BAD_STATE;
    op->bits += static_cast<uint64_t>(length) * 8;
    while (length--) {
        op->block[op->used++] = *input++;
        if (op->used == 64) { sha_block(op->state, op->block); op->used = 0; }
    }
    return PSA_SUCCESS;
}
extern "C" psa_status_t psa_hash_finish(psa_hash_operation_t *op, uint8_t *hash, size_t size, size_t *length) {
    if (!op->active) return PSA_ERROR_BAD_STATE;
    if (size < 32) return PSA_ERROR_BUFFER_TOO_SMALL;
    const uint64_t bits = op->bits;
    const uint8_t one = 0x80, zero = 0;
    psa_hash_update(op, &one, 1);
    while (op->used != 56) psa_hash_update(op, &zero, 1);
    uint8_t len[8];
    for (int i = 0; i < 8; ++i) len[i] = static_cast<uint8_t>(bits >> (56 - 8 * i));
    psa_hash_update(op, len, 8);
    for (int i = 0; i < 8; ++i) for (int j = 0; j < 4; ++j) hash[4 * i + j] = static_cast<uint8_t>(op->state[i] >> (24 - 8 * j));
    *length = 32;
    op->active = 0;
    return PSA_SUCCESS;
}
extern "C" psa_status_t psa_hash_abort(psa_hash_operation_t *op) { op->active = 0; return PSA_SUCCESS; }

// ------------------------------------------------------------------------------------------------------------ setup
void sim_runtime_init() {
    if (const char *dir = getenv("SIM_DIR")) g_dir = dir;
    mkdir(g_dir.c_str(), 0755);
    if (const char *f = getenv("SIM_STACK_FACTOR")) g_stack_factor = atof(f);
    if (const char *f = getenv("SIM_WDT_SCALE")) g_wdt_scale = atof(f);
    if (const char *r = getenv("SIM_RESET_REASON")) g_reset_reason = static_cast<uint32_t>(atoi(r));
    if (const char *r = getenv("SIM_CHIP_REV")) g_chip_rev = static_cast<uint32_t>(atoi(r));
    if (const char *s = getenv("SIM_SEED")) random_state = strtoull(s, nullptr, 0) | 1;
    // A new boot draws new numbers (the board's RNG is hardware noise), yet a run stays repeatable from its seed.
    if (const char *b = getenv("SIM_BOOT")) random_state = (random_state ^ (strtoull(b, nullptr, 0) * 0xD1B54A32D192ED03ULL)) | 1;
    if (const char *s = getenv("SIM_SPEED")) sim_clock_set(atof(s), -1);
    if (const char *f = getenv("SIM_FROZEN")) sim_clock_set(0, atoi(f) != 0);
    trace_file = fopen((g_dir + "/trace.jsonl").c_str(), "a");
    if (const char *list = getenv("SIM_FAULTS")) {  // "name,name:3,name:-1"
        std::stringstream all(list);
        std::string item;
        while (std::getline(all, item, ',')) {
            if (item.empty()) continue;
            const auto colon = item.find(':');
            sim_fault_arm(item.substr(0, colon), colon == std::string::npos ? 1 : atoi(item.c_str() + colon + 1));
        }
    }
}
