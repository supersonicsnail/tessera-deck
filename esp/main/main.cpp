#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"
#include "bsp/esp-bsp.h"
#include "bsp/display.h"

#include <atomic>
#include <new>
#include <cstdint>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <climits>
#include <cerrno>
#include <fcntl.h>
#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_attr.h"
#include "esp_app_desc.h"
#include "esp_timer.h"
#include "deck_images.h"
#include "frame_bench.h"
#include "protocol_version.h"
#include "sdkconfig.h"
#include "driver/uart.h"
#include "driver/uart_vfs.h"
#include "esp_system.h"
#include "esp_random.h"
#include "esp_rom_sys.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "esp_ota_ops.h"
#include "driver/gpio.h"
#include "esp_littlefs.h"
#include "esp_task_wdt.h"
#include "psa/crypto.h"
#include <algorithm>
#include <atomic>
#include <ctime>
#include <sys/stat.h>
#include <unistd.h>

extern "C" {
#include "deck_model.h"
#include "link/host_link.h"
#include "link/link_server.h"
#include "link/link_store.h"
#include "link_commands.h"
#include "wifi_service.h"
#include "time_service.h"
#include "ui/ui.h"
}

static const char *TAG = "tessera";
static const char *const BOARD_ID = "tessera-p4-ws10";  /* Waveshare ESP32-P4-WIFI6-DB + 10.1-DSI-TOUCH-A */

/* The host link: UART0 through the board's CH343P USB-UART bridge, 921600 baud (sdkconfig.defaults). Replies and logs
 * share it through stdout. */
static constexpr uart_port_t HOST_UART = static_cast<uart_port_t>(CONFIG_ESP_CONSOLE_UART_NUM);

static void host_link_start(void)
{
    ESP_ERROR_CHECK(uart_driver_install(HOST_UART, 8192, 8192, 0, nullptr, 0));
    uart_vfs_dev_use_driver(HOST_UART);
}

/* Waits up to 5 ms for input. uart_read_bytes waits for the whole count, so it asks only for what has arrived. */
static int usb_read(uint8_t *buffer, size_t size)
{
    size_t ready = 0;
    uart_get_buffered_data_len(HOST_UART, &ready);
    return uart_read_bytes(HOST_UART, buffer, static_cast<uint32_t>(ready ? std::min(ready, size) : 1), pdMS_TO_TICKS(5));  /* short: a key press waits for this read before it is sent */
}

/* The console's output when USB is its destination: straight to the UART driver's 8 KB TX ring buffer in one call
 * (fwrite through uart_vfs sends one byte per uart_write_bytes call and locks per byte, stalling for several ms). */
static void usb_write(const char *data, size_t len)
{
    uart_write_bytes(HOST_UART, data, len);
}

/* Backlight level restored by AD_DISPLAY_WAKE; set by the host with AD_BRIGHTNESS
 * and kept in NVS so the panel boots at the chosen level, not at full power. */
static int s_brightness = 100;
#ifdef TESSERA_DARK_BENCH
/* Only the console task changes this after startup. A visual test renews
 * AD_TEST_LIGHT before 60 seconds. A reboot or explicit dim-to-zero cancels it. */
static int64_t test_light_until;
#endif

static esp_err_t set_backlight(int level)
{
#ifdef TESSERA_DARK_BENCH
    if (esp_timer_get_time() >= test_light_until) level = 0;
#endif
    return bsp_display_brightness_set(level);
}

static const char *SETTINGS_NAMESPACE = "tessera";
/* Set once the boot screen's first frame is on the glass; the backlight waits for it. */
static std::atomic<bool> s_boot_drawn{false};

/* Save only settled positions, off the display task. No messages or device names go to flash. */
static deck_place_t saved_place{};
static void flush_place(void)
{
    static deck_place_t pending{};
    static int64_t changed;
    deck_place_t place{};
    deck_model_place(&place);
    if (memcmp(&pending, &place, sizeof(place))) { pending = place; changed = esp_timer_get_time(); return; }
    if (!memcmp(&place, &saved_place, sizeof(place))) return;
    const int64_t now = esp_timer_get_time();
    if (now - changed < 1500000) return;
    changed = now;
    nvs_handle_t handle;
    if (nvs_open(SETTINGS_NAMESPACE, NVS_READWRITE, &handle) != ESP_OK) return;
    if (nvs_set_blob(handle, "place1", &place, sizeof(place)) == ESP_OK && nvs_commit(handle) == ESP_OK)
        saved_place = place;
    nvs_close(handle);
}

static int s_rotation = CONFIG_TESSERA_DISPLAY_ROTATION == 270 ? 270 : 90;

static void load_brightness(void)
{
    nvs_handle_t handle;
    uint8_t value = 0;
    int16_t rot = 0;
    if (nvs_open(SETTINGS_NAMESPACE, NVS_READONLY, &handle) != ESP_OK) return;
    size_t size = sizeof(saved_place);
    if (nvs_get_blob(handle, "place1", &saved_place, &size) == ESP_OK && size == sizeof(saved_place)) {
        saved_place.thread[8] = 0;
        deck_model_set_place(&saved_place);
    }
    if (nvs_get_u8(handle, "brightness", &value) == ESP_OK && value >= 1 && value <= 100) s_brightness = value;
    if (nvs_get_i16(handle, "rotation", &rot) == ESP_OK && (rot == 90 || rot == 270)) s_rotation = rot;
    nvs_close(handle);
}

static void save_rotation(int degrees)
{
    nvs_handle_t handle;
    int16_t stored = 0;
    if (nvs_open(SETTINGS_NAMESPACE, NVS_READWRITE, &handle) != ESP_OK) return;
    if (nvs_get_i16(handle, "rotation", &stored) != ESP_OK || stored != degrees) {
        if (nvs_set_i16(handle, "rotation", static_cast<int16_t>(degrees)) == ESP_OK) nvs_commit(handle);
    }
    nvs_close(handle);
}

static void save_brightness(int level)
{
    nvs_handle_t handle;
    uint8_t stored = 0;
    if (nvs_open(SETTINGS_NAMESPACE, NVS_READWRITE, &handle) != ESP_OK) return;
    /* The host repeats the level on every connect; only write real changes. */
    if (nvs_get_u8(handle, "brightness", &stored) != ESP_OK || stored != level) {
        if (nvs_set_u8(handle, "brightness", static_cast<uint8_t>(level)) == ESP_OK) nvs_commit(handle);
    }
    nvs_close(handle);
}

/* The level is applied at once but written to NVS at most once per BRIGHTNESS_SAVE_INTERVAL_US: a port writer
 * looping AD_BRIGHTNESS 10/11 would otherwise commit on every line and wear out the small NVS partition. */
static constexpr int64_t BRIGHTNESS_SAVE_INTERVAL_US = 60LL * 1000000;
static int s_brightness_pending = 0;  /* 0 while nothing waits to be saved */
static int64_t s_brightness_saved_at = -BRIGHTNESS_SAVE_INTERVAL_US;

static void brightness_save_soon(int level)
{
    s_brightness_pending = level;
}

static void brightness_flush_if_due(void)
{
    if (s_brightness_pending == 0) return;
    const int64_t now = esp_timer_get_time();
    if (now - s_brightness_saved_at < BRIGHTNESS_SAVE_INTERVAL_US) return;
    s_brightness_saved_at = now;
    save_brightness(s_brightness_pending);
    s_brightness_pending = 0;
}

/* Presence (docs/WIFI.md): a panel that a computer uses over Wi-Fi is not tied to it by a cable, so when no computer
 * has spoken for PRESENCE_AWAY_MS it shows the clock with "Laptop not connected", goes dark after PRESENCE_DARK_US,
 * and a touch then lights the clock again for PRESENCE_TOUCH_US. A panel paired with no computer (USB only) keeps
 * the old behaviour: its keys with NO PC. When a computer speaks again the panel returns to the keys, lit. */
#define PRESENCE_AWAY_MS 6000
#define PRESENCE_DARK_US (10LL * 60 * 1000000)
#define PRESENCE_TOUCH_US (30LL * 1000000)
#define PRESENCE_LINE "Laptop not connected"
typedef enum { PRESENCE_HERE, PRESENCE_CLOCK, PRESENCE_DARK } presence_t;
static presence_t s_presence = PRESENCE_HERE;
static int64_t s_presence_dark_at = 0;   /* when the clock goes dark */
static int64_t s_presence_checked = 0;
static bool s_presence_paired = false;   /* a pc device is paired: read once a second, not on every byte */
static int s_away_lit = -1;              /* the backlight the away clock last set */
#define PRESENCE_CLOCK_LEVEL 15          /* the away clock by day; at night the night level if lower */

/* The away clock's backlight: 15 %, the night level when that is lower, never above the level the keys use. */
static int away_level(void)
{
    const int night = time_service_night_level();
    int level = night > 0 && night < PRESENCE_CLOCK_LEVEL ? night : PRESENCE_CLOCK_LEVEL;
    return level < s_brightness ? level : s_brightness;
}

static void presence_return(void)
{
    s_presence = PRESENCE_HERE;
    deck_model_set_ambient("");
    deck_model_request_screen(DECK_SCREEN_DECK);
    deck_model_set_dimmed(false);
    (void)bsp_display_set_panel_on(true);
    set_backlight(s_brightness);
}

/* Called once per loop; `woke` when a touch just woke a dimmed panel. */
static void presence_tick(bool woke)
{
    const int64_t now = esp_timer_get_time();
    if (now - s_presence_checked > 1000000) {
        s_presence_checked = now;
        s_presence_paired = link_store_has_role(LINK_ROLE_PC);
    }
    const bool here = !s_presence_paired || deck_model_host_linked(PRESENCE_AWAY_MS);
    if (here) {
        if (s_presence != PRESENCE_HERE) presence_return();
        return;
    }
    switch (s_presence) {
    case PRESENCE_HERE:
        s_presence = PRESENCE_CLOCK;
        s_presence_dark_at = now + PRESENCE_DARK_US;
        deck_model_set_ambient(PRESENCE_LINE);
        deck_model_request_screen(DECK_SCREEN_AMBIENT);
        s_away_lit = -1;
        break;
    case PRESENCE_CLOCK:
        if (away_level() != s_away_lit && !deck_model_dimmed()) {  /* also when the night hours begin or end */
            s_away_lit = away_level();
            set_backlight(s_away_lit);
        }
        if (now >= s_presence_dark_at) {
            s_presence = PRESENCE_DARK;
            deck_model_request_screen(DECK_SCREEN_AMBIENT);  /* a touch may have left the clock for the keys */
            set_backlight(0);
            deck_model_set_dimmed(true);  /* the next touch only wakes */
        }
        break;
    case PRESENCE_DARK:
        if (woke) {  /* the main loop lit the panel again: the clock, for a while */
            s_presence = PRESENCE_CLOCK;
            s_presence_dark_at = now + PRESENCE_TOUCH_US;
            s_away_lit = -1;  /* the wake lit it at the keys' level: the clock's comes on the next tick */
            deck_model_request_screen(DECK_SCREEN_AMBIENT);
        } else if (!bsp_display_brightness_fading() && bsp_display_is_panel_on()) {
            /* Backlight has finished fading to 0: put the JD9365 panel into sleep-in (0x95 power untouched). */
            (void)bsp_display_set_panel_on(false);
        }
        break;
    }
}

/* Offline resilience: the last layout the host pushed is kept as a file on the storage partition, with the
 * previous good copy beside it, so a panel that boots without the PC shows its keys instead of the factory sample.
 * Flash is written rarely: only when the key structure changed (not for every live label) and at most once per
 * LAYOUT_SAVE_INTERVAL_US. */
static const char *STORE_PATH = "/store", *STORE_LABEL = "storage";
static const char *LAYOUT_FILE = "/store/layout.json", *LAYOUT_BACKUP = "/store/layout.bak",
                  *LAYOUT_TEMP = "/store/layout.tmp";
/* All one AD_CFG push can carry (cfg_buf), so every layout is kept; reported as layoutMax. */
static constexpr size_t LAYOUT_MAX = 16384;
static constexpr int64_t LAYOUT_SAVE_INTERVAL_US = 10LL * 60 * 1000000;
static std::string s_layout_pending;
static uint32_t s_layout_version_seen = 0;
static std::atomic<uint32_t> s_layout_version_saved{0};  /* set by the save task */
static int64_t s_layout_saved_at = -LAYOUT_SAVE_INTERVAL_US;
static std::atomic<int64_t> s_layout_saved_unix{0};  /* reported as layoutSaved; 0 while unknown */
static std::atomic<bool> s_layout_saving{false};      /* a save task is running */
static std::atomic<bool> s_store_ready{false};

/* LittleFS on the storage partition (its table entry still says spiffs: the table never changes, and LittleFS finds
 * the partition by its label). SPIFFS scanned the whole 2 MB partition on every open, unlink and rename: a save took
 * 5 s on the board, with the console task, and so keys and the host link, stuck behind it. */
static esp_err_t store_register(bool format)
{
    esp_vfs_littlefs_conf_t conf = {};
    conf.base_path = STORE_PATH;
    conf.partition_label = STORE_LABEL;
    conf.format_if_mount_failed = format;
    return esp_vfs_littlefs_register(&conf);
}

/* A partition that holds no LittleFS yet (a full install, or the SPIFFS of older firmware) is formatted off the boot
 * path; the host pushes the layout again anyway. */
static void store_format_task(void *)
{
    const esp_err_t result = store_register(true);
    s_store_ready = result == ESP_OK;
    if (result != ESP_OK) ESP_LOGW(TAG, "storage partition unavailable: %s", esp_err_to_name(result));
    vTaskDelete(nullptr);
}

static void store_mount(void)
{
    if (store_register(false) == ESP_OK) s_store_ready = true;
    else if (xTaskCreate(store_format_task, "ad_store_fmt", 4096, nullptr, 1, nullptr) != pdPASS)
        ESP_LOGW(TAG, "storage partition not mounted");
}

static int64_t unix_now(void)
{
    const time_t now = time(nullptr);
    return now > 1600000000 ? static_cast<int64_t>(now) : 0;  /* before the host set the clock it is 1970 */
}

static bool layout_write(const std::string &json)
{
    FILE *file = fopen(LAYOUT_TEMP, "wb");
    if (!file) return false;
    bool ok = fwrite(json.data(), 1, json.size(), file) == json.size();
    ok = fclose(file) == 0 && ok;
    if (!ok) { unlink(LAYOUT_TEMP); return false; }
    /* The current file was a layout the panel accepted: it becomes the previous good copy. */
    unlink(LAYOUT_BACKUP);
    rename(LAYOUT_FILE, LAYOUT_BACKUP);  /* fails harmlessly when nothing was saved yet */
    return rename(LAYOUT_TEMP, LAYOUT_FILE) == 0;
}

static void layout_remember(const char *json)
{
    const uint32_t version = deck_model_buttons_version();
    if (version == s_layout_version_saved) return;  /* only live values changed */
    s_layout_pending = json;
    s_layout_version_seen = version;
}

/* A save erases flash blocks (up to about a second on the board), so it runs in a task of its own, made for each
 * save, and the console task, which carries the keys and the host link, never waits for it. */
struct LayoutSave {
    std::string json;
    uint32_t version;
};

static void layout_save_task(void *arg)
{
    LayoutSave *job = static_cast<LayoutSave *>(arg);
    if (layout_write(job->json)) {
        s_layout_version_saved = job->version;
        s_layout_saved_unix = unix_now();
    } else {
        ESP_LOGW(TAG, "could not save the layout for offline use");
    }
    delete job;
    s_layout_saving = false;
    vTaskDelete(nullptr);
}

static void layout_flush_if_due(void)
{
    if (s_layout_pending.empty() || s_layout_version_seen == s_layout_version_saved || !s_store_ready ||
        s_layout_saving)
        return;
    const int64_t now = esp_timer_get_time();
    if (now - s_layout_saved_at < LAYOUT_SAVE_INTERVAL_US) return;
    s_layout_saved_at = now;  /* a failed save is tried again next interval */
    LayoutSave *job = new (std::nothrow) LayoutSave{s_layout_pending, s_layout_version_seen};
    s_layout_saving = true;
    /* Below the console (5), LVGL (4) and its drawing (3); the stack in internal RAM, as flash writes need. */
    if (!job || xTaskCreate(layout_save_task, "ad_layout_save", 6144, job, 1, nullptr) != pdPASS) {
        delete job;
        s_layout_saving = false;
        ESP_LOGW(TAG, "could not start the layout save");
    }
}

static bool layout_load(const char *path)
{
    FILE *file = fopen(path, "rb");
    if (!file) return false;
    std::string json(LAYOUT_MAX + 1, '\0');
    const size_t size = fread(json.data(), 1, LAYOUT_MAX + 1, file);
    fclose(file);
    if (size == 0 || size > LAYOUT_MAX) return false;
    json.resize(size);
    EXT_RAM_BSS_ATTR static deck_button_t buttons[DECK_MAX_BUTTONS];  /* static: up to 5 KB, and this runs once, at boot */
    int count = 0;
    deck_grid_t saved{};
    if (deck_model_layout_from_json(json.c_str(), nullptr, buttons, DECK_MAX_BUTTONS, &count, &saved) != DECK_LAYOUT_OK)
        return false;
    /* Saved for another grid (the panel switched since, or older firmware saved it as 6 x 3): rearranged by the
     * rules of docs/GRID.md until the host pushes the page for this grid. */
    const deck_grid_t grid = deck_model_grid();
    if (!deck_grid_equal(saved, grid)) count = deck_grid_convert(buttons, count, saved, grid);
    if (!deck_model_replace_buttons(buttons, count)) return false;
    for(int i=0;i<count;++i)deck_image_restore(buttons[i].icon);
    struct stat info = {};
    if (stat(path, &info) == 0 && info.st_mtime > 1600000000) s_layout_saved_unix = info.st_mtime;
    ESP_LOGI(TAG, "restored the last layout from %s: %d buttons", path, count);
    s_layout_version_saved = deck_model_buttons_version();
    return true;
}

/* The key grid (docs/GRID.md): 6 x 3, 7 x 4 or 8 x 4. The panel starts on 7 x 4 and keeps the user's choice (AD_GRID)
 * in NVS. */
static const char *GRID_KEY = "grid";

static void grid_setup(void)
{
    static const deck_grid_t offered[] = {{6, 3}, {7, 4}, {8, 4}};
    deck_model_offer_grids(offered, sizeof(offered) / sizeof(offered[0]));
    deck_grid_t grid = {7, 4};
    nvs_handle_t handle;
    uint8_t value = 0;
    if (nvs_open(SETTINGS_NAMESPACE, NVS_READONLY, &handle) == ESP_OK) {
        if (nvs_get_u8(handle, GRID_KEY, &value) == ESP_OK) {
            const deck_grid_t chosen = {static_cast<uint8_t>(value >> 4), static_cast<uint8_t>(value & 15)};
            if (deck_model_grid_offered(chosen)) grid = chosen;
        }
        nvs_close(handle);
    }
    deck_model_set_grid(grid);
}

static void grid_save(deck_grid_t grid)
{
    nvs_handle_t handle;
    uint8_t stored = 0;
    const uint8_t value = static_cast<uint8_t>(grid.cols << 4 | grid.rows);
    if (nvs_open(SETTINGS_NAMESPACE, NVS_READWRITE, &handle) != ESP_OK) return;
    if (nvs_get_u8(handle, GRID_KEY, &stored) != ESP_OK || stored != value) {
        if (nvs_set_u8(handle, GRID_KEY, value) == ESP_OK) nvs_commit(handle);
    }
    nvs_close(handle);
}

static void layout_restore(void)
{
    if (s_store_ready && !layout_load(LAYOUT_FILE)) layout_load(LAYOUT_BACKUP);  /* a torn save falls back */
}

/* The to-do list and the ticks the PC has not confirmed (deck_model.h), so the screen works while the PC is off. A
 * tick is saved within TODO_SAVE_DELAY_US, off the console task like the layout; a few KB, so a save is quick. */
static const char *TODO_FILE = "/store/todo.json", *TODO_TEMP = "/store/todo.tmp";
static constexpr size_t TODO_FILE_MAX = 16384;
static constexpr int64_t TODO_SAVE_DELAY_US = 2LL * 1000000;
static uint32_t s_todo_version_seen = 0;
static int64_t s_todo_changed_at = 0;
static std::atomic<uint32_t> s_todo_version_saved{0};
static std::atomic<bool> s_todo_saving{false};

static void todo_save_task(void *)
{
    uint32_t version = 0;
    char *json = deck_model_todo_save_json(&version);
    bool ok = false;
    if (json && strlen(json) <= TODO_FILE_MAX) {
        FILE *file = fopen(TODO_TEMP, "wb");
        if (file) {
            const size_t size = strlen(json);
            ok = fwrite(json, 1, size, file) == size;
            ok = fclose(file) == 0 && ok;
            ok = ok && (unlink(TODO_FILE), rename(TODO_TEMP, TODO_FILE) == 0);
            if (!ok) unlink(TODO_TEMP);
        }
    }
    free(json);
    if (ok) s_todo_version_saved = version;
    else ESP_LOGW(TAG, "could not save the to-do list");
    s_todo_saving = false;
    vTaskDelete(nullptr);
}

static void todo_flush_if_due(void)
{
    const uint32_t version = deck_model_todo_version();
    const int64_t now = esp_timer_get_time();
    if (version != s_todo_version_seen) { s_todo_version_seen = version; s_todo_changed_at = now; }  /* a burst saves once */
    if (version == s_todo_version_saved || !s_store_ready || s_todo_saving || now - s_todo_changed_at < TODO_SAVE_DELAY_US)
        return;
    s_todo_saving = true;
    if (xTaskCreate(todo_save_task, "ad_todo_save", 6144, nullptr, 1, nullptr) != pdPASS) {
        s_todo_saving = false;
        s_todo_changed_at = now;  /* try again after the delay */
    }
}

static void todo_restore(void)
{
    if (!s_store_ready) return;
    FILE *file = fopen(TODO_FILE, "rb");
    if (!file) return;
    std::string json(TODO_FILE_MAX + 1, '\0');
    const size_t size = fread(json.data(), 1, TODO_FILE_MAX + 1, file);
    fclose(file);
    if (size == 0 || size > TODO_FILE_MAX) return;
    json.resize(size);
    if (deck_model_todo_restore(json.c_str())) s_todo_version_saved = s_todo_version_seen = deck_model_todo_version();
    else ESP_LOGW(TAG, "the saved to-do list was not readable");
}

/* esp_reset_reason() as the handshake's "reset" word; the host warns about the crash-like ones. */
static const char *reset_reason_name(void)
{
    switch (esp_reset_reason()) {
    case ESP_RST_POWERON: return "poweron";
    case ESP_RST_SW: return "sw";
    case ESP_RST_PANIC: case ESP_RST_CPU_LOCKUP: return "panic";
    case ESP_RST_INT_WDT: return "int_wdt";
    case ESP_RST_TASK_WDT: return "task_wdt";
    case ESP_RST_WDT: return "wdt";
    case ESP_RST_BROWNOUT: case ESP_RST_PWR_GLITCH: return "brownout";
    case ESP_RST_DEEPSLEEP: return "deepsleep";
    case ESP_RST_EXT: case ESP_RST_USB: case ESP_RST_JTAG: return "ext";  /* esptool resets over USB */
    default: return "unknown";
    }
}

/* A firmware booted from a fresh OTA slot is on probation: confirm it once the host talked to it (or it ran for
 * a minute), otherwise the bootloader returns to the previous slot on the next reset. */
static bool s_app_confirmed = false;
static void app_confirm(void)
{
    if (s_app_confirmed) return;
    s_app_confirmed = true;
    const esp_err_t result = esp_ota_mark_app_valid_cancel_rollback();
    if (result != ESP_OK) ESP_LOGW(TAG, "could not confirm this firmware: %s", esp_err_to_name(result));
}

/* Over-USB update: AD_OTA_BEGIN <size> <sha256hex>, AD_OTA_DATA <offset> <hex> (in order, at most OTA_CHUNK bytes),
 * AD_OTA_END. The image goes into the idle slot; only a complete image with the right SHA-256 that ESP-IDF also
 * accepts as a well-formed app image becomes the boot slot. Both checks are integrity only, not authenticity: the
 * sender supplies the SHA-256 itself and secure boot / signed apps are off, so anyone who can open the COM port can
 * install any firmware (as esptool can over the same port). Signed updates would need secure boot v2 and eFuses.
 * Data is acknowledged every OTA_ACK_BYTES, which paces the host. */
static constexpr size_t OTA_CHUNK = 512, OTA_ACK_BYTES = 2048;  /* OTA_CHUNK, OTA_WINDOW in host/panel_serial.py */
struct OtaJob {
    esp_ota_handle_t handle = 0;
    const esp_partition_t *slot = nullptr;
    size_t size = 0, received = 0;
    uint8_t sha[32] = {};
    psa_hash_operation_t hash = PSA_HASH_OPERATION_INIT;
    bool active = false;
};
static OtaJob s_ota;

static void ota_abort(void)
{
    if (s_ota.active) {
        esp_ota_abort(s_ota.handle);
        psa_hash_abort(&s_ota.hash);
    }
    s_ota.active = false;
}

static int hex_value(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* Decodes exactly strlen(hex)/2 bytes into out; false for odd length, too much data or a non-hex digit. */
static bool hex_decode(const char *hex, uint8_t *out, size_t capacity, size_t *length)
{
    const size_t digits = strlen(hex);
    if (digits % 2 || digits / 2 > capacity) return false;
    for (size_t i = 0; i < digits / 2; ++i) {
        const int high = hex_value(hex[2 * i]), low = hex_value(hex[2 * i + 1]);
        if (high < 0 || low < 0) return false;
        out[i] = static_cast<uint8_t>(high << 4 | low);
    }
    *length = digits / 2;
    return true;
}

static void ota_reply(const char *command, const char *result)
{
    link_printf("%s %s\n", command, result);
    host_link_flush();
}

static void ota_begin(const char *args)
{
    unsigned size = 0;
    char digest[65] = {};
    char extra = 0;
    ota_abort();
    s_ota.slot = esp_ota_get_next_update_partition(nullptr);
    size_t sha_length = 0;
    if (sscanf(args, "%u %64s %c", &size, digest, &extra) != 2 || strlen(digest) != 64 ||
        !hex_decode(digest, s_ota.sha, sizeof(s_ota.sha), &sha_length)) return ota_reply("AD_OTA_BEGIN", "FAIL usage");
    if (!s_ota.slot) return ota_reply("AD_OTA_BEGIN", "FAIL no_slot");
    if (size == 0 || size > s_ota.slot->size) return ota_reply("AD_OTA_BEGIN", "FAIL too_big");
    /* Sequential writes erase one sector at a time, so no single call blocks the task for seconds. */
    esp_err_t result = esp_ota_begin(s_ota.slot, OTA_WITH_SEQUENTIAL_WRITES, &s_ota.handle);
    if (result != ESP_OK) return ota_reply("AD_OTA_BEGIN", "FAIL begin");
    s_ota.hash = PSA_HASH_OPERATION_INIT;
    if (psa_hash_setup(&s_ota.hash, PSA_ALG_SHA_256) != PSA_SUCCESS) {
        esp_ota_abort(s_ota.handle);
        return ota_reply("AD_OTA_BEGIN", "FAIL hash");
    }
    s_ota.size = size;
    s_ota.received = 0;
    s_ota.active = true;
    ESP_LOGI(TAG, "receiving %u bytes of firmware into %s", size, s_ota.slot->label);
    ota_reply("AD_OTA_BEGIN", "OK");
}

/* The bytes of one AD_OTA_BIN piece (Wi-Fi binary transfer); answered after every piece. */
static void ota_bytes(unsigned long offset, const uint8_t *data, size_t length)
{
    if (!s_ota.active) return ota_reply("AD_OTA_DATA", "FAIL not_started");
    if (offset != s_ota.received) { ota_abort(); return ota_reply("AD_OTA_DATA", "FAIL offset"); }
    if (!length || s_ota.received + length > s_ota.size) { ota_abort(); return ota_reply("AD_OTA_DATA", "FAIL too_long"); }
    if (esp_ota_write(s_ota.handle, data, length) != ESP_OK ||
        psa_hash_update(&s_ota.hash, data, length) != PSA_SUCCESS) {
        ota_abort();
        return ota_reply("AD_OTA_DATA", "FAIL write");
    }
    s_ota.received += length;
    link_printf("AD_OTA_DATA OK %u\n", static_cast<unsigned>(s_ota.received));
    host_link_flush();
}

static void ota_data(char *args)
{
    if (!s_ota.active) return ota_reply("AD_OTA_DATA", "FAIL not_started");
    char *end = nullptr;
    const unsigned long offset = strtoul(args, &end, 10);
    if (end == args || *end != ' ') { ota_abort(); return ota_reply("AD_OTA_DATA", "FAIL usage"); }
    if (offset != s_ota.received) { ota_abort(); return ota_reply("AD_OTA_DATA", "FAIL offset"); }
    uint8_t chunk[OTA_CHUNK];
    size_t length = 0;
    if (!hex_decode(end + 1, chunk, sizeof(chunk), &length) || length == 0) {
        ota_abort();
        return ota_reply("AD_OTA_DATA", "FAIL data");
    }
    if (s_ota.received + length > s_ota.size) { ota_abort(); return ota_reply("AD_OTA_DATA", "FAIL too_long"); }
    if (esp_ota_write(s_ota.handle, chunk, length) != ESP_OK ||
        psa_hash_update(&s_ota.hash, chunk, length) != PSA_SUCCESS) {
        ota_abort();
        return ota_reply("AD_OTA_DATA", "FAIL write");
    }
    s_ota.received += length;
    if (s_ota.received % OTA_ACK_BYTES == 0 || s_ota.received == s_ota.size) {
        link_printf("AD_OTA_DATA OK %u\n", static_cast<unsigned>(s_ota.received));
        host_link_flush();
    }
}

static void ota_end(void)
{
    if (!s_ota.active || s_ota.received != s_ota.size) { ota_abort(); return ota_reply("AD_OTA_END", "FAIL incomplete"); }
    uint8_t digest[32];
    size_t digest_length = 0;
    const bool hashed = psa_hash_finish(&s_ota.hash, digest, sizeof(digest), &digest_length) == PSA_SUCCESS;
    s_ota.active = false;
    if (!hashed || digest_length != sizeof(digest) || memcmp(digest, s_ota.sha, sizeof(digest))) {
        esp_ota_abort(s_ota.handle);
        return ota_reply("AD_OTA_END", "FAIL checksum");
    }
    if (esp_ota_end(s_ota.handle) != ESP_OK) return ota_reply("AD_OTA_END", "FAIL invalid_image");
    if (esp_ota_set_boot_partition(s_ota.slot) != ESP_OK) return ota_reply("AD_OTA_END", "FAIL boot_slot");
    ota_reply("AD_OTA_END", "OK");
    ESP_LOGI(TAG, "firmware update written to %s; restarting", s_ota.slot->label);
    vTaskDelay(pdMS_TO_TICKS(300));  /* let the answer leave over USB */
    esp_restart();
}

static void ota_command(char *line)
{
    if (!strncmp(line, "AD_OTA_BEGIN ", 13)) ota_begin(line + 13);
    else if (!strncmp(line, "AD_OTA_DATA ", 12)) ota_data(line + 12);
    else if (!strcmp(line, "AD_OTA_END")) ota_end();
    else if (!strcmp(line, "AD_OTA_ABORT")) { ota_abort(); ota_reply("AD_OTA_ABORT", "OK"); }
    else ota_reply(line, "INVALID");
}

/* The LVGL task belongs to esp_lvgl_port, so it is watched from a timer that runs in it: a UI stuck for
 * CONFIG_ESP_TASK_WDT_TIMEOUT_S restarts the panel. */
static void lvgl_watchdog(lv_timer_t *)
{
    static bool subscribed = false;
    if (!subscribed) subscribed = esp_task_wdt_add(nullptr) == ESP_OK;
    if (subscribed) esp_task_wdt_reset();
}

/* Screen updates since the last get_info, and how long the slowest took to draw and send to the panel.
 * The host and the docs read these to tell how busy the screen is. */
static std::atomic<uint32_t> s_draws{0}, s_draw_max_us{0};
static void draw_timing(lv_event_t *event)
{
    static int64_t started = 0;
    if (lv_event_get_code(event) == LV_EVENT_RENDER_START) { started = esp_timer_get_time(); return; }
    const uint32_t took = static_cast<uint32_t>(esp_timer_get_time() - started);
    ++s_draws;
    if (took > s_draw_max_us) s_draw_max_us = took;
}

/* Parse "<digits>" within [low, high]; returns false for anything else. */
static bool parse_percent(const char *text, long low, long high, int *out)
{
    char *end = nullptr;
    long value = strtol(text, &end, 10);
    if (end == text || *end != '\0' || value < low || value > high) return false;
    *out = static_cast<int>(value);
    return true;
}
/* Binary pieces (AD_IMG_BIN, AD_OTA_BIN): the most bytes one may carry, and how long the rest of one may take. */
#define BIN_PIECE_MAX 16384
#define BIN_STALL_US (2LL * 1000000)
/* How long half a line may keep the other links waiting. Pulling the USB cable or a restarting PC leaves a stray byte. */
#define LINE_STALL_US (1LL * 1000000)

/* USB console: line protocol with the Windows host. The panel has no network
 * stack; the host link (UART0 through the board's CH343 bridge) is the only transport. */
static void usb_console_task(void *)
{
    static uint8_t received[2048];
    int rx_size = 0, rx_at = 0;
    char line[1100];
    size_t used = 0;
    bool overflow = false;
    int deck_events_emitted = 0;
    /* Accumulator for the chunked AD_CFG_BEGIN/DATA/END config push. */
    static char *cfg_buf = static_cast<char *>(heap_caps_calloc(1, LAYOUT_MAX + 1, MALLOC_CAP_SPIRAM));
    size_t cfg_len = 0;
    bool cfg_active = false;
    bool cfg_too_big = false;
    int cfg_step = 0;  /* -1 or +1: the push is a page kept ahead, not the one to show */
    /* A binary piece (docs/WIFI.md, binary transfer): "AD_IMG_BIN <offset> <length>" or "AD_OTA_BIN …", then exactly
     * <length> raw bytes from the same source. They are collected here between reads, so the loop never blocks. */
    static uint8_t *bin_buf = static_cast<uint8_t *>(heap_caps_malloc(BIN_PIECE_MAX, MALLOC_CAP_SPIRAM));
    size_t bin_left = 0, bin_got = 0;
    unsigned long bin_offset = 0;
    char bin_kind = 0;        /* 'I' image, 'O' firmware, 'D' refused (the bytes are read and dropped) */
    int64_t bin_heard = 0;
    int64_t line_heard = 0;   /* the last bytes from the source of the line being read */
    const uint32_t boot_id = esp_random();
    const char *const reset_reason = reset_reason_name();
    uint32_t wake_seen = deck_model_wake_sequence();
    bool wifi_busy = false;
    /* A hung loop restarts the panel (CONFIG_ESP_TASK_WDT_TIMEOUT_S); every read below returns within 5 ms. */
    const bool watched = esp_task_wdt_add(nullptr) == ESP_OK;
    for (;;) {
        /* Housekeeping once per read, not once per byte: an image upload is hundreds of KB. */
        if (rx_at >= rx_size) {
        if (watched) esp_task_wdt_reset();
#ifdef TESSERA_DARK_BENCH
        if (test_light_until && esp_timer_get_time() >= test_light_until &&
            set_backlight(0) == ESP_OK) {
            test_light_until = 0;
            link_printf("AD_TEST_DARK OK 0\n");
            host_link_flush();
        }
#endif
        if (!s_app_confirmed && esp_timer_get_time() > 60LL * 1000000) app_confirm();
        /* A touch on the dimmed panel: restore the backlight here and tell the
         * host, which resets its idle timer instead of seeing a key press. */
        const uint32_t wake = deck_model_wake_sequence();
        if (wake != wake_seen) {
            wake_seen = wake;
            /* An AD_DISPLAY_DIM that was already in the buffer may have dimmed again after the touch: the panel is lit
             * now, so it is not dimmed, or the next tap would only "wake" it. */
            deck_model_set_dimmed(false);
            (void)bsp_display_set_panel_on(true);
            set_backlight(s_brightness);
            link_printf("{\"type\":\"wake\"}\n");
            host_link_flush_to(HOST_LINK_CONTROL);
            presence_tick(true);
        } else {
            presence_tick(false);
        }
        bsp_display_brightness_tick(esp_timer_get_time());
        layout_flush_if_due();
        todo_flush_if_due();
        brightness_flush_if_due();
        flush_place();
        /* The about sheet's slider: apply at once, save and tell the host when the finger lifts. */
        int wanted_level = 0;
        bool save_level = false;
        if (deck_model_take_brightness_request(&wanted_level, &save_level)) {
            s_brightness = wanted_level;
            if (!deck_model_dimmed()) set_backlight(s_brightness);
            if (save_level) {
                brightness_save_soon(s_brightness);
                link_printf("{\"type\":\"brightness\",\"level\":%d}\n", s_brightness);
                host_link_flush_to(HOST_LINK_CONTROL);
            }
        }
        if (deck_model_take_touch_return()) {
            link_printf("{\"type\":\"screen\",\"name\":\"deck\",\"by\":\"touch\"}\n");
            host_link_flush_to(HOST_LINK_CONTROL);
        }
        /* Touches on the T3 and mixer screens: the UI wrote each one as a finished JSON line. */
        char touched[128];
        while (deck_model_take_line(touched, sizeof(touched))) {
            link_printf("%s\n", touched);
            /* T3 taps go to whoever runs the T3 screen (the laptop or the Zima server); mixer taps to the PC */
            host_link_flush_to(strstr(touched, "\"type\":\"t3\"") ? HOST_LINK_T3 : HOST_LINK_CONTROL);
        }
        /* Stream Deck behaviour: every physical key press is pushed to the
         * connected host immediately as a JSON line on this console, so no
         * network path is needed for the deck to act. */
        int last_event = deck_model_last_event_id();
        if (last_event > deck_events_emitted) {
            deck_event_t events[8];
            int count = deck_model_events_since(deck_events_emitted, events, 8);
            for (int i = 0; i < count; ++i) {
                cJSON *event = cJSON_CreateObject();
                cJSON_AddStringToObject(event, "type", "deck_event");
                cJSON_AddNumberToObject(event, "id", events[i].id);
                cJSON_AddNumberToObject(event, "button", events[i].button_id);
                cJSON_AddStringToObject(event, "label", events[i].label);
                if (events[i].hold) cJSON_AddTrueToObject(event, "hold");
                char *text = cJSON_PrintUnformatted(event);
                if (text) { link_printf("%s\n", text); cJSON_free(text); }
                cJSON_Delete(event);
                deck_events_emitted = events[i].id;
            }
            host_link_flush_to(HOST_LINK_CONTROL);
        }
            /* Power save off while a device is connected over Wi-Fi: modem sleep delays key presses. */
            const bool linked = link_server_online() > 0;
            if (linked != wifi_busy) {
                wifi_busy = linked;
                wifi_service_set_busy(linked);
            }
            rx_size = host_link_read(received, sizeof(received), used == 0 && !overflow && !bin_left);
            rx_at = 0;
            if (rx_size == HOST_LINK_GONE) {  /* the session of a half-read line ended: drop that half */
                used = 0;
                overflow = false;
                rx_size = 0;
                bin_left = 0;
            }
            if (bin_left && rx_size <= 0 && esp_timer_get_time() - bin_heard > BIN_STALL_US) {
                bin_left = 0;  /* the rest never came: lines are read again, and the upload is refused */
                if (bin_kind == 'I') { std::string none; deck_image_bytes(UINT_MAX, nullptr, 0, none); }
                if (bin_kind == 'O') ota_abort();
                link_printf("%s\n", bin_kind == 'O' ? "AD_OTA_DATA FAIL stalled" : "AD_IMG_DATA INVALID");
                host_link_flush();
            }
            if ((used || overflow) && !bin_left && rx_size <= 0 && esp_timer_get_time() - line_heard > LINE_STALL_US &&
                host_link_others_waiting()) {
                used = 0;  /* the rest never came: drop that half, so the next read takes the others */
                overflow = false;
            }
            if (rx_size <= 0) continue;
            line_heard = esp_timer_get_time();
            if (bin_left) bin_heard = line_heard;
        }
        if (bin_left) {
            const size_t take = std::min(bin_left, static_cast<size_t>(rx_size - rx_at));
            if (bin_kind != 'D') memcpy(bin_buf + bin_got, received + rx_at, take);
            rx_at += static_cast<int>(take);
            bin_got += take;
            bin_left -= take;
            if (bin_left) continue;
            if (bin_kind == 'O') {
                ota_bytes(bin_offset, bin_buf, bin_got);
            } else if (bin_kind == 'I') {
                std::string reply;
                deck_image_bytes(static_cast<unsigned>(bin_offset), bin_buf, bin_got, reply);
                link_printf("%s\n", reply.c_str());
                host_link_flush();
            }
            continue;
        }
        int ch = received[rx_at++];
        if (ch == '\r') continue;
        if (ch != '\n') {
            if (used + 1 < sizeof(line)) line[used++] = (char)ch;
            else overflow = true;
            continue;
        }
        line[used] = '\0';
        if (!overflow && used) {
            host_link_note_line(line);
            if (host_link_source_is_pc()) deck_model_note_host();  /* the Zima server is not the PC */
        }
        /* A binary piece follows this line: its bytes are taken before anything else can read them as lines. */
        if (!overflow && (!strncmp(line, "AD_IMG_BIN ", 11) || !strncmp(line, "AD_OTA_BIN ", 11))) {
            unsigned long offset = 0, length = 0;
            char extra = 0;
            const bool ok = sscanf(line + 11, "%lu %lu %c", &offset, &length, &extra) == 2 && length >= 1 &&
                            length <= BIN_PIECE_MAX && bin_buf;
            used = 0;
            if (!ok) {  /* the length is unknown, so nothing can be skipped: refuse the upload */
                if (line[3] == 'O') ota_abort();
                link_printf("%s\n", line[3] == 'O' ? "AD_OTA_DATA FAIL usage" : "AD_IMG_DATA INVALID");
                host_link_flush();
                continue;
            }
            const bool allowed = host_link_allowed(line);
            bin_kind = !allowed ? 'D' : line[3] == 'O' ? 'O' : 'I';
            bin_offset = offset;
            bin_left = length;
            bin_got = 0;
            bin_heard = esp_timer_get_time();
            if (!allowed) {
                link_printf("%.10s DENIED\n", line);
                host_link_flush();
            }
            continue;
        }
        /* A server device may only drive the T3 screen (docs/WIFI.md, roles). */
        if (!overflow && used && !host_link_allowed(line)) {
            link_printf("%.*s DENIED\n", static_cast<int>(strcspn(line, " ")), line);
            host_link_flush();
            used = 0;
            continue;
        }
        if (!overflow && link_command(line)) {
            host_link_flush();
            memset(line, 0, sizeof(line));
            used = 0;
            continue;
        }
        std::string image_reply;
        if (!overflow && strncmp(line, "AD_OTA_", 7) == 0) {
            ota_command(line);
            used = 0;
            continue;
        }
        if (!overflow && deck_image_command(line, image_reply)) {
            if (!image_reply.empty()) {link_printf("%s\n", image_reply.c_str());host_link_flush();}
            used=0;overflow=false;
            continue;
        }
        if (!overflow && line[0] == '{') {
            cJSON *request=cJSON_Parse(line);
            const cJSON *cmd=cJSON_GetObjectItemCaseSensitive(request,"cmd");
            if(cJSON_IsString(cmd)&&!strcmp(cmd->valuestring,"get_info")) {
                cJSON *reply=cJSON_CreateObject();const esp_app_desc_t *app=esp_app_get_description();
                cJSON_AddStringToObject(reply,"type","info");cJSON_AddStringToObject(reply,"boardId",BOARD_ID);
                cJSON_AddStringToObject(reply,"firmwareVersion",app->version);cJSON_AddNumberToObject(reply,"bootId",boot_id);
                cJSON_AddNumberToObject(reply,"protocol",TESSERA_PROTOCOL);
                {const deck_grid_t grid=deck_model_grid();cJSON_AddNumberToObject(reply,"cols",grid.cols);cJSON_AddNumberToObject(reply,"rows",grid.rows);
                 deck_grid_t offered[DECK_GRIDS_MAX];const int offered_count=deck_model_grids(offered,DECK_GRIDS_MAX);
                 cJSON *grids=cJSON_AddArrayToObject(reply,"grids");
                 for(int i=0;i<offered_count;++i){cJSON *pair=cJSON_CreateArray();cJSON_AddItemToArray(pair,cJSON_CreateNumber(offered[i].cols));
                     cJSON_AddItemToArray(pair,cJSON_CreateNumber(offered[i].rows));cJSON_AddItemToArray(grids,pair);}}
                cJSON_AddNumberToObject(reply,"uptime",esp_timer_get_time()/1000000);cJSON_AddNumberToObject(reply,"heap",heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
                cJSON_AddNumberToObject(reply,"psramFree",heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
                /* The screen as the UI sees it (landscape) and the image cache size. */
                cJSON_AddNumberToObject(reply,"w",BSP_SCREEN_W);cJSON_AddNumberToObject(reply,"h",BSP_SCREEN_H);
                cJSON_AddNumberToObject(reply,"rotation",s_rotation);
                cJSON_AddNumberToObject(reply,"imgCache",static_cast<double>(deck_image_cache_limit()));
                cJSON_AddStringToObject(reply,"reset",reset_reason);cJSON_AddNumberToObject(reply,"ota",1);
                cJSON_AddNumberToObject(reply,"imgAck",1);  /* "AD_IMG_BEGIN <id> <bytes> <crc> ack", see deck_images.cpp */
                cJSON_AddNumberToObject(reply,"bin",BIN_PIECE_MAX);  /* AD_IMG_BIN / AD_OTA_BIN pieces up to this size */
                cJSON_AddNumberToObject(reply,"quick",1);
                cJSON_AddNumberToObject(reply,"notify",1);  /* shows AD_NOTIFY as a banner; older firmware gets a Windows notification */
                cJSON_AddNumberToObject(reply,"statsMax",DECK_STATS_MAX);  /* readings on the status screen; a host that finds none sends 8 */
                /* Sizes the host would otherwise assume (docs/GRID.md); the 1280 x 800 layout raises some of them. */
                cJSON_AddNumberToObject(reply,"layoutMax",LAYOUT_MAX);cJSON_AddNumberToObject(reply,"imgSize",deck_image_size(deck_model_grid().cols));
                cJSON_AddNumberToObject(reply,"imgHas",1);
                cJSON_AddNumberToObject(reply,"imgBpp",3);
                cJSON_AddNumberToObject(reply,"railMax",DECK_RAIL_MAX);cJSON_AddNumberToObject(reply,"fadersMax",DECK_FADERS_MAX);
                cJSON_AddNumberToObject(reply,"t3Max",DECK_T3_MAX);
                cJSON_AddNumberToObject(reply,"discordMax",DECK_DISCORD_MAX);
                cJSON_AddNumberToObject(reply,"spotifyRows",DECK_SPOTIFY_ROWS);
                cJSON_AddNumberToObject(reply,"todoMax",DECK_TODO_MAX);  /* the to-do screen: AD_TODO, and "todo" on the rail */
                cJSON_AddNumberToObject(reply,"ahead",1);  /* takes the pages either side ahead (AD_CFG_BEGIN -1/+1): swipes follow the finger */
                link_add_info(reply);  /* protocol 6: wifi, link, devices, linkPort (docs/WIFI.md) */  /* the T3 screen; the host sends AD_T3 only to a panel that has it */
                cJSON_AddNumberToObject(reply,"layoutSaved",static_cast<double>(s_layout_saved_unix.load()));
                cJSON_AddNumberToObject(reply,"draws",s_draws.exchange(0));
                cJSON_AddNumberToObject(reply,"drawMaxMs",s_draw_max_us.exchange(0)/1000.0);
                if(bsp_display_headless())cJSON_AddNumberToObject(reply,"screen",0);  /* no screen answered at start */
                app_confirm();  /* the host can talk to this firmware: keep it */
                char *text=cJSON_PrintUnformatted(reply);
                if(text){link_printf("%s\n",text);cJSON_free(text);}cJSON_Delete(reply);host_link_flush();
            }
            cJSON_Delete(request);
            memset(line, 0, sizeof(line));
            used = 0;
            overflow = false;
            continue;
        }
        /* Cockpit screens (protocol 4): one JSON line each for the mixer and the PC's readings. The T3 screen has
         * three: its lanes, the opened thread, and that thread's message in pieces (host/t3_link.py). */
        if (!overflow && strncmp(line, "AD_T3 ", 6) == 0) {
            link_printf("AD_T3 %s\n", deck_model_t3_from_json(line + 6) ? "OK" : "INVALID");
            host_link_flush();
        }
        if (!overflow && strncmp(line, "AD_T3_DETAIL ", 13) == 0) {
            link_printf("AD_T3_DETAIL %s\n", deck_model_t3_detail_from_json(line + 13) ? "OK" : "INVALID");
            host_link_flush();
        }
        if (!overflow && strncmp(line, "AD_T3_TILE ", 11) == 0) {
            if (!deck_model_t3_tile_from_json(line + 11)) link_printf("AD_T3_TILE INVALID\n");
            host_link_flush();
        }
        if (!overflow && strncmp(line, "AD_T3_TEXT ", 11) == 0) {
            link_printf("AD_T3_TEXT %s\n", deck_model_t3_text_from_json(line + 11) ? "OK" : "INVALID");
            host_link_flush();
        }
        if (!overflow && strncmp(line, "AD_TODO ", 8) == 0) {
            link_printf("AD_TODO %s\n", deck_model_todo_from_json(line + 8) ? "OK" : "INVALID");
            host_link_flush();
        }
        if (!overflow && strncmp(line, "AD_RAIL ", 8) == 0) {
            link_printf("AD_RAIL %s\n", deck_model_rail_from_json(line + 8) ? "OK" : "INVALID");
            host_link_flush();
        }
        if (!overflow && strncmp(line, "AD_VIEW ", 8) == 0) {
            static const char *const names[] = {"keys", "t3", "mixer", "status", "todo", "discord", "spotify"};
            int view = -1;
            for (int i = 0; i < 7; ++i) if (!strcmp(line + 8, names[i])) view = i;
            if (!strcmp(line + 8, "agents")) view = 1;  /* an older host's name for the T3 screen */
            if (view >= 0) deck_model_request_view(view);
            link_printf("AD_VIEW %s\n", view >= 0 ? "OK" : "INVALID");
            host_link_flush();
        }
        if (!overflow && strncmp(line, "AD_SPOTIFY_NOW ", 15) == 0) {
            link_printf("AD_SPOTIFY_NOW %s\n", deck_model_spotify_now_from_json(line + 15) ? "OK" : "INVALID");
            host_link_flush();
        }
        if (!overflow && strncmp(line, "AD_SPOTIFY_LIST ", 16) == 0) {
            link_printf("AD_SPOTIFY_LIST %s\n", deck_model_spotify_list_from_json(line + 16) ? "OK" : "INVALID");
            host_link_flush();
        }
        if (!overflow && strncmp(line, "AD_DISCORD ", 11) == 0) {
            link_printf("AD_DISCORD %s\n", deck_model_discord_from_json(line + 11) ? "OK" : "INVALID");
            host_link_flush();
        }
        if (!overflow && strncmp(line, "AD_MIXER ", 9) == 0) {
            link_printf("AD_MIXER %s\n", deck_model_faders_from_json(line + 9) ? "OK" : "INVALID");
            host_link_flush();
        }
        if (!overflow && strncmp(line, "AD_STATS ", 9) == 0) {
            link_printf("AD_STATS %s\n", deck_model_stats_from_json(line + 9) ? "OK" : "INVALID");
            host_link_flush();
        }
        if (!overflow && strcmp(line, "FQ_BENCH") == 0) {  /* speed test for the road to 60 fps, never sent by the host */
            const std::string report = frame_bench_run();
            link_printf("FQ_BENCH %s\n", report.c_str());
            host_link_flush();
        }
        if (!overflow && strncmp(line, "FQ_SWIPE ", 9) == 0) {  /* speed tests: a finger played back (bsp_touch_inject) */
            int x0, y0, x1, y1, move_ms, hold_ms = 0;
            const int got = sscanf(line + 9, "%d %d %d %d %d %d", &x0, &y0, &x1, &y1, &move_ms, &hold_ms);
            const bool ok = got >= 5 && move_ms >= 0 && hold_ms >= 0 &&
                            bsp_touch_inject(x0, y0, x1, y1, static_cast<uint32_t>(move_ms), static_cast<uint32_t>(hold_ms));
            link_printf("FQ_SWIPE %s\n", ok ? "OK" : "INVALID");
            host_link_flush();
        }
        if (!overflow && strncmp(line, "FQ_REDRAW", 9) == 0) {  /* speed tests: FQ_REDRAW [runs] [dry] */
            int runs = 10;
            sscanf(line + 9, "%d", &runs);
            const std::string report = frame_bench_redraw(runs, strstr(line, "dry") != nullptr);
            link_printf("FQ_REDRAW %s\n", report.c_str());
            host_link_flush();
        }
        if (!overflow && strncmp(line, "FQ_PROF ", 8) == 0) {  /* speed tests: FQ_PROF start | stop | dump */
            const char *what = line + 8;
            if (!strcmp(what, "start")) {
                link_printf("FQ_PROF %s\n", bsp_prof_start() ? "OK" : "NONE");
            } else if (!strcmp(what, "stop")) {
                bsp_prof_stop();
                link_printf("FQ_PROF OK\n");
            } else if (!strcmp(what, "dump")) {
                for (int core = 0; core < 2; ++core) {
                    const uint32_t *pcs = nullptr;
                    const int n = bsp_prof_samples(core, &pcs);
                    for (int at = 0; at < n; at += 256) {
                        char chunk[256 * 9 + 32];
                        int len = snprintf(chunk, sizeof(chunk), "FQ_PROF c%d", core);
                        for (int i = at; i < n && i < at + 256; ++i) len += snprintf(chunk + len, sizeof(chunk) - len, " %08x", (unsigned)pcs[i]);
                        link_printf("%s\n", chunk);
                        host_link_flush();
                    }
                }
                link_printf("FQ_PROF END\n");
            } else {
                link_printf("FQ_PROF INVALID\n");
            }
            host_link_flush();
        }
        if (!overflow && strncmp(line, "FQ_TL ", 6) == 0) {  /* speed tests: FQ_TL start | stop | dump (LVGL timeline) */
            const char *what = line + 6;
            if (!strcmp(what, "start")) {
                link_printf("FQ_TL %s\n", bsp_tl_start() ? "OK" : "NONE");
            } else if (!strcmp(what, "stop")) {
                bsp_tl_stop();
                link_printf("FQ_TL OK\n");
            } else if (!strncmp(what, "dump", 4)) {  /* FQ_TL dump <from>: 256 events from there, then their names */
                const uint32_t *words = nullptr;
                const int n = bsp_tl_events(&words);
                int from = 0;
                sscanf(what + 4, "%d", &from);
                EXT_RAM_BSS_ATTR static uint32_t names[512];
                int named = 0;
                const int upto = std::min(n, from + 256);
                for (int at = std::max(from, 0); at < upto; at += 32) {
                    char chunk[32 * 36 + 32];
                    int len = snprintf(chunk, sizeof(chunk), "FQ_TL e");
                    for (int i = at; i < upto && i < at + 32; ++i) {
                        const uint32_t *e = words + 4 * i;
                        len += snprintf(chunk + len, sizeof(chunk) - len, " %08x %08x %08x %x", (unsigned)e[0], (unsigned)e[1],
                                        (unsigned)e[2], (unsigned)e[3]);
                        for (int k = 1; k <= ((e[3] & 0x100u) ? 1 : 2); ++k) {  /* a value event's task word is the value */
                            bool known = false;
                            for (int j = 0; j < named && !known; ++j) known = names[j] == e[k];
                            if (!known && named < 512) names[named++] = e[k];
                        }
                    }
                    link_printf("%s\n", chunk);
                    host_link_flush();
                }
#ifndef SIM_SDKCONFIG
                for (int j = 0; j < named; ++j) {  /* tags are strings in flash; tasks (in RAM) have names */
                    const uint32_t a = names[j];
                    const char *text = "?";
                    if (a >= 0x4FF00000u && a < 0x4FFC0000u) {  /* internal RAM: a task (TCBs live there) */
                        text = pcTaskGetName((TaskHandle_t)(uintptr_t)a);
                    } else if (a >= 0x40000000u && a < 0x4C000000u) {  /* flash, or rodata copied to PSRAM */
                        text = (const char *)(uintptr_t)a;
                    }
                    link_printf("FQ_TL s %08x %.48s\n", (unsigned)a, text ? text : "?");
                }
#endif
                link_printf("FQ_TL END %d %d\n", upto, n);
            } else {
                link_printf("FQ_TL INVALID\n");
            }
            host_link_flush();
        }
        if (!overflow && strcmp(line, "FQ_FLUSH") == 0) {  /* speed tests: PPA flush shapes */
            EXT_RAM_BSS_ATTR static char out[1024];
            out[0] = '\0';
            if (bsp_display_lock(2000)) {
                bsp_display_bench_flush(out, sizeof(out));
                lv_obj_invalidate(lv_screen_active());
                bsp_display_unlock();
            }
            link_printf("FQ_FLUSH %s\n", out);
            host_link_flush();
        }
        if (!overflow && strcmp(line, "FQ_COPY") == 0) {  /* speed tests: PSRAM to PSRAM copies */
            EXT_RAM_BSS_ATTR static char out[1024];
            out[0] = '\0';
            if (bsp_display_lock(2000)) {
                bsp_display_bench_copy(out, sizeof(out));
                bsp_display_unlock();
            }
            link_printf("FQ_COPY %s\n", out);
            host_link_flush();
        }
        if (!overflow && strcmp(line, "FQ_TRACE") == 0) {  /* speed tests: the frames shown since the last FQ_TRACE */
            constexpr size_t kTraceJson = 256 * 64;
            char *json = static_cast<char *>(heap_caps_malloc(kTraceJson, MALLOC_CAP_SPIRAM));
            if (json) {
                bsp_display_trace_json(json, kTraceJson);
                link_printf("FQ_TRACE %s\n", json);
                heap_caps_free(json);
            } else {
                link_printf("FQ_TRACE []\n");
            }
            host_link_flush();
        }
        if (!overflow && strcmp(line, "FQ_UI_STATUS") == 0) {
            char *labels = static_cast<char *>(heap_caps_malloc(4096, MALLOC_CAP_SPIRAM));
            int screen = -1;
            if (labels && bsp_display_lock(200)) {
                screen = ui_debug_visible_text(labels, 4096);
                bsp_display_unlock();
            }
            cJSON *status = cJSON_CreateObject();
            if (status) {
                cJSON_AddNumberToObject(status, "screen", screen);
                cJSON_AddStringToObject(status, "labels", screen >= 0 ? labels : "UI busy");
                char *text = cJSON_PrintUnformatted(status);
                if (text) { link_printf("FQ_UI_STATUS %s\n", text); cJSON_free(text); }
                cJSON_Delete(status);
                host_link_flush();
            }
            heap_caps_free(labels);
        }
        if (!overflow && (strcmp(line, "AD_CFG_BEGIN") == 0 || strcmp(line, "AD_CFG_BEGIN -1") == 0 ||
                          strcmp(line, "AD_CFG_BEGIN +1") == 0)) {
            /* With -1 or +1: the page before or after the one shown, kept for a swipe (deck_model_set_neighbour). */
            cfg_step = line[12] == ' ' ? (line[13] == '-' ? -1 : 1) : 0;
            cfg_active = true;
            cfg_too_big = false;
            cfg_len = 0;
            if (cfg_buf) cfg_buf[0] = '\0';
            link_printf("AD_CFG_BEGIN OK\n");
            host_link_flush();
        }
        if (!overflow && strncmp(line, "AD_CFG_DATA ", 12) == 0 && cfg_active) {
            size_t chunk = strlen(line + 12);
            if (!cfg_buf || cfg_len + chunk > LAYOUT_MAX) {
                cfg_active = false;
                cfg_too_big = true;  /* answered once, at AD_CFG_END, so the host gets exactly one reply */
            } else {
                memcpy(cfg_buf + cfg_len, line + 12, chunk);
                cfg_len += chunk;
                cfg_buf[cfg_len] = '\0';
            }
        }
        if (!overflow && strcmp(line, "AD_CFG_END") == 0) {
            const deck_grid_t grid = deck_model_grid();
            deck_layout_result_t parsed = DECK_LAYOUT_INVALID;
            deck_button_t buttons[DECK_MAX_BUTTONS];
            int count = 0;
            if (cfg_active && cfg_buf)
                parsed = deck_model_layout_from_json(cfg_buf, &grid, buttons, DECK_MAX_BUTTONS, &count, nullptr);
            /* The page's name (the host adds it from protocol "ahead" on): for a page kept ahead, and to drop a push of
             * the page a swipe just left, which can cross the swipe on the link. "none": no page that way. */
            char page[DECK_CONTEXT_TEXT_MAX + 1] = "", of[DECK_CONTEXT_TEXT_MAX + 1] = "";
            bool none = false;
            if (cfg_active && cfg_buf) {
                if (cJSON *root = cJSON_Parse(cfg_buf)) {
                    const cJSON *name = cJSON_GetObjectItemCaseSensitive(root, "page");
                    if (cJSON_IsString(name)) snprintf(page, sizeof(page), "%s", name->valuestring);
                    none = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "none"));
                    const cJSON *centre = cJSON_GetObjectItemCaseSensitive(root, "of");  /* the page it is beside */
                    if (cJSON_IsString(centre)) snprintf(of, sizeof(of), "%s", centre->valuestring);
                    cJSON_Delete(root);
                }
            }
            /* Another page than the one shown, not by a swipe: the pages kept either side were the old page's. */
            if (cfg_active && !cfg_step && parsed == DECK_LAYOUT_OK && page[0] && !deck_model_page_left(page) &&
                strcmp(page, deck_model_context().page) != 0)
                deck_model_clear_neighbours();
            if (cfg_active && !cfg_step && parsed == DECK_LAYOUT_OK && page[0]) deck_model_page_acknowledged(page);
            if (cfg_active && cfg_step && of[0] && strcmp(of, deck_model_context().page) != 0) {
                link_printf("AD_CFG_END OK 0\n");  /* beside a page no longer shown (a swipe crossed it): dropped */
            } else if (cfg_active && cfg_step && none) {
                deck_model_set_neighbour(cfg_step, nullptr, -1, "");
                link_printf("AD_CFG_END OK 0\n");
            } else if (cfg_active && cfg_step && parsed == DECK_LAYOUT_OK) {
                deck_model_set_neighbour(cfg_step, buttons, count, page);
                link_printf("AD_CFG_END OK %d\n", count);
            } else if (cfg_active && !cfg_step && parsed == DECK_LAYOUT_OK && page[0] && deck_model_page_left(page)) {
                link_printf("AD_CFG_END OK %d\n", count);  /* the page a swipe has just left: the host is moving on */
            } else if (parsed == DECK_LAYOUT_OTHER_GRID) {
                link_printf("AD_CFG_END GRID %dx%d\n", grid.cols, grid.rows);  /* the host reads get_info again */
            } else if (cfg_active && cfg_buf) {
                if (parsed == DECK_LAYOUT_OK && deck_model_replace_buttons(buttons, count)) {
                    ESP_LOGI(TAG, "deck reprogrammed over USB: %d buttons", count);
                    layout_remember(cfg_buf);
                    std::vector<std::string> icons;
                    for (int n = 0; n < count; ++n) icons.emplace_back(buttons[n].icon);
                    deck_image_keep(icons);  /* trims the image cache as the host trims its record of it */
                    link_printf("AD_CFG_END OK %d\n", count);
                } else {
                    link_printf("AD_CFG_END INVALID\n");
                }
            } else if (cfg_too_big) {
                link_printf("AD_CFG_END TOO_BIG %u\n", static_cast<unsigned>(LAYOUT_MAX));
            } else {
                link_printf("AD_CFG_END INVALID\n");
            }
            cfg_active = false;
            cfg_too_big = false;
            cfg_len = 0;
            host_link_flush();
        }
        if (!overflow && strncmp(line,"AD_CONTEXT ",11)==0) {
            cJSON *context = cJSON_Parse(line + 11);
            const cJSON *profile = cJSON_GetObjectItemCaseSensitive(context, "profile");
            const cJSON *page = cJSON_GetObjectItemCaseSensitive(context, "page");
            const cJSON *back = cJSON_GetObjectItemCaseSensitive(context, "canBack");
            if (cJSON_IsString(profile) && cJSON_IsString(page) && deck_model_page_left(page->valuestring)) {
                link_printf("AD_CONTEXT OK\n");  /* the page a swipe has just left, sent before the host heard of it */
            } else if (cJSON_IsString(profile) && cJSON_IsString(page)) {
                deck_model_page_acknowledged(page->valuestring);
                if (strcmp(profile->valuestring, deck_model_context().profile) != 0) deck_model_clear_neighbours();
                const auto whole = [context](const char *name) {  /* the swipe positions; absent or odd means 0 */
                    const cJSON *item = cJSON_GetObjectItemCaseSensitive(context, name);
                    return cJSON_IsNumber(item) && item->valuedouble >= 0 && item->valuedouble <= 255 ? item->valueint : 0;
                };
                deck_model_set_context_at(profile->valuestring, page->valuestring, cJSON_IsTrue(back), whole("pageNo"),
                                          whole("pages"), whole("profileNo"), whole("profiles"));
                link_printf("AD_CONTEXT OK\n");
            } else {
                link_printf("AD_CONTEXT INVALID\n");
            }
            cJSON_Delete(context);
            host_link_flush();
        }
        if (!overflow && strncmp(line, "AD_FEEDBACK ", 12) == 0) {
            /* Host confirms a key action: "AD_FEEDBACK ok|alert <id>" */
            char kind[8] = {};
            int id = 0;
            if (sscanf(line + 12, "%7s %d", kind, &id) == 2 && id > 0) {
                deck_model_request_feedback(id, strcmp(kind, "alert") == 0
                                                   ? DECK_FEEDBACK_ALERT
                                                   : DECK_FEEDBACK_OK);
                link_printf("AD_FEEDBACK OK\n");
            } else {
                link_printf("AD_FEEDBACK INVALID\n");
            }
            host_link_flush();
        }
        if (!overflow && strncmp(line, "AD_GRID ", 8) == 0) {
            /* Switches to one of the board's grids and keeps it; the keys on show are rearranged and redrawn. */
            deck_grid_t grid{};
            if (deck_grid_parse(line + 8, &grid) && deck_model_set_grid(grid)) {
                grid_save(grid);
                link_printf("AD_GRID OK %dx%d\n", grid.cols, grid.rows);
            } else {
                link_printf("AD_GRID INVALID\n");
            }
            host_link_flush();
        }
        if (!overflow && strncmp(line, "AD_PRESS ", 9) == 0) {
            /* Simulate a key press from the host (deck testing over USB). */
            int id = atoi(line + 9);
            uint32_t event = deck_model_record_press(id);
            link_printf("AD_PRESS %s\n", event ? "OK" : "UNKNOWN");
            host_link_flush();
        }
        if (!overflow && (!strcmp(line,"AD_SCREEN deck") || !strcmp(line,"AD_SCREEN ambient"))) {
            deck_model_request_screen(line[10] == 'd' ? DECK_SCREEN_DECK : DECK_SCREEN_AMBIENT);
            link_printf("{\"type\":\"screen\",\"queued\":true}\n");
            host_link_flush();
        }
        if (!overflow && (!strncmp(line, "AD_OUTPUT ", 10) || !strncmp(line, "AD_INPUT ", 9))) {
            const bool mic = line[3] == 'I';
            deck_model_set_endpoint(mic, line + (mic ? 9 : 10));
            host_link_flush();
        }
        if (!overflow && strncmp(line, "AD_NOTIFY ", 10) == 0) {
            /* "AD_NOTIFY <level> <seconds> <text>": the UI shows it on its own timer. The text is never echoed. */
            link_printf("AD_NOTIFY %s\n", deck_model_notice_from_line(line + 10) ? "OK" : "INVALID");
            host_link_flush();
        }
        if (!overflow && strncmp(line, "AD_AMBIENT", 10) == 0 && (line[10] == '\0' || line[10] == ' ')) {
            deck_model_set_ambient(line[10] == ' ' ? line + 11 : "");
            link_printf("AD_AMBIENT OK\n");
            host_link_flush();
        }
        if (!overflow && strncmp(line, "AD_BRIGHTNESS ", 14) == 0) {
            int level = 0;
            if (parse_percent(line + 14, 1, 100, &level)) {
                s_brightness = level;
                brightness_save_soon(level);
                deck_model_set_brightness(level);
                deck_model_set_dimmed(false);
                esp_err_t result = set_backlight(s_brightness);
                link_printf("AD_BRIGHTNESS %s %d\n", result == ESP_OK ? "OK" : "FAILED", s_brightness);
            } else {
                link_printf("AD_BRIGHTNESS INVALID\n");
            }
            host_link_flush();
        }
        if (!overflow && strncmp(line, "AD_ROTATION ", 12) == 0) {
            int deg = 0;
            if (!strcmp(line + 12, "90")) deg = 90;
            else if (!strcmp(line + 12, "270")) deg = 270;
            if (deg) {
                esp_err_t result = ESP_OK;
                if (deg != s_rotation) {
                    if (bsp_display_lock(500)) {
                        ui_rotation_changed();
                        result = bsp_display_set_rotation(deg);
                        bsp_display_unlock();
                    } else {
                        result = ESP_ERR_TIMEOUT;
                    }
                    if (result == ESP_OK) {
                        s_rotation = deg;
                        save_rotation(deg);
                    }
                }
                link_printf("AD_ROTATION %s %d\n", result == ESP_OK ? "OK" : "FAILED", s_rotation);
            } else {
                link_printf("AD_ROTATION INVALID\n");
            }
            host_link_flush();
        }
        if (!overflow && (!strcmp(line, "AD_PANEL_LOCK 1") || !strcmp(line, "AD_PANEL_LOCK 0"))) {
            deck_model_set_locked(line[14] == '1');
            link_printf("AD_PANEL_LOCK OK %c\n", line[14]);
            host_link_flush();
        }
#ifdef TESSERA_DARK_BENCH
        if (!overflow && !strncmp(line, "AD_TEST_C5 ", 11)) { /* bench only: 0 holds the Wi-Fi chip in reset, 1 lets go */
            gpio_set_level(static_cast<gpio_num_t>(54), line[11] == '1');
            link_printf("AD_TEST_C5 OK\n"); host_link_flush();
        }
        if (!overflow && strcmp(line, "AD_TEST_LIGHT") == 0) {
            test_light_until = esp_timer_get_time() + 60LL * 1000000;
            const esp_err_t result = set_backlight(s_brightness);
            if (result != ESP_OK) test_light_until = esp_timer_get_time();
            else deck_model_set_dimmed(false);
            link_printf("AD_TEST_LIGHT %s\n", result == ESP_OK ? "OK" : "FAILED");
            host_link_flush();
        }
#endif
        if (!overflow && strncmp(line, "AD_DISPLAY_DIM ", 15) == 0) {
            int level = 0;
            if (parse_percent(line + 15, 0, 100, &level)) {
#ifdef TESSERA_DARK_BENCH
                if (!level && test_light_until) test_light_until = esp_timer_get_time();
#endif
                esp_err_t result = set_backlight(level);
                if (result == ESP_OK) {
                    deck_model_set_dimmed(true);
#ifdef TESSERA_DARK_BENCH
                    if (!level) test_light_until = 0;
#endif
                }
                link_printf("AD_DISPLAY_DIM %s %d\n", result == ESP_OK ? "OK" : "FAILED", level);
            } else {
                link_printf("AD_DISPLAY_DIM INVALID\n");
            }
            host_link_flush();
        }
        if (!overflow && strcmp(line, "AD_DISPLAY_WAKE") == 0) {
            /* The host sends this with every page and every key's feedback. Only a dimmed panel needs the full
             * redraw: on an awake one it drew the whole screen twice more on each page change. */
            const bool was_dimmed = deck_model_dimmed();
            (void)bsp_display_set_panel_on(true);
            esp_err_t result = set_backlight(s_brightness);
            deck_model_set_dimmed(false);
            bool queued = false;
            if (result == ESP_OK && was_dimmed && bsp_display_lock(200)) {
                queued = lv_async_call([](void *) {
                    if (lv_screen_active()) lv_obj_invalidate(lv_screen_active());
                }, nullptr) == LV_RESULT_OK;
                bsp_display_unlock();
            }
            link_printf("AD_DISPLAY_WAKE %s %s\n", esp_err_to_name(result), queued ? "QUEUED" : "NO_REDRAW");
            host_link_flush();
        }
        if (!overflow && strncmp(line, "AD_NIGHT ", 9) == 0) {
            /* "AD_NIGHT 22:00 07:00 30": night hours the panel applies by itself while no computer is there; "off". */
            int from_h = 0, from_m = 0, to_h = 0, to_m = 0, level = 0;
            bool ok = false;
            if (!strcmp(line + 9, "off")) {
                time_service_set_night(0, 0, 30);
                ok = true;
            } else if (sscanf(line + 9, "%2d:%2d %2d:%2d %3d", &from_h, &from_m, &to_h, &to_m, &level) == 5 &&
                       from_h >= 0 && from_h < 24 && to_h >= 0 && to_h < 24 && from_m >= 0 && from_m < 60 &&
                       to_m >= 0 && to_m < 60 && level >= 1 && level <= 100) {
                time_service_set_night(from_h * 60 + from_m, to_h * 60 + to_m, level);
                ok = true;
            }
            link_printf("AD_NIGHT %s\n", ok ? "OK" : "INVALID");
            host_link_flush();
        }
        if (!overflow && strncmp(line, "AD_TIME ", 8) == 0) {
            /* Local PC time "YYYY-MM-DDTHH:MM:SS": the clock works without Wi-Fi. */
            int year = 0, month = 0, day = 0, hour = 0, minute = 0, second = 0;
            const bool parsed = sscanf(line + 8, "%4d-%2d-%2dT%2d:%2d:%2d", &year, &month, &day,
                                       &hour, &minute, &second) == 6;
            /* Then optionally " 12h" or " 24h", and the computer's offset from UTC in minutes (" +330"). */
            char hours[4] = "";
            int offset = TIME_OFFSET_UNKNOWN;
            const char *rest = strchr(line + 8, ' ');
            if (rest) {
                char sign = 0;
                int minutes = 0;
                const int got = sscanf(rest, " %3s %c%d", hours, &sign, &minutes);
                if (got == 3 && (sign == '+' || sign == '-')) offset = sign == '-' ? -minutes : minutes;
            }
            const bool set = parsed && time_service_set_from_host(year, month, day, hour, minute, second, offset);
            if (set && (!strcmp(hours, "12h") || !strcmp(hours, "24h"))) time_service_set_12h(hours[0] == '1');
            link_printf("AD_TIME %s\n", set ? "OK" : "INVALID");
            host_link_flush();
        }
        memset(line, 0, sizeof(line));
        used = 0;
        overflow = false;
    }
}

extern "C" void app_main(void)
{
    /* Keep the scarce internal/DMA heap for the panel and the SDIO driver: only what asks for it by name gets it. The keys
     * alone make thousands of allocations of a few bytes, 20 KB of it, and Wi-Fi then ran out of packet buffers. */
    heap_caps_malloc_extmem_enable(0);
    host_link_start();
    host_link_init(usb_read, usb_write);
    deck_model_init();
    /* Idempotent; the stored brightness must be readable before the display starts. A full or newer-format
       partition is erased and set up again (the usual ESP-IDF recovery): otherwise nothing is ever stored again. */
    esp_err_t nvs = nvs_flash_init();
    if (nvs == ESP_ERR_NVS_NO_FREE_PAGES || nvs == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "Settings storage was reset (%s)", esp_err_to_name(nvs));
        nvs = nvs_flash_erase() == ESP_OK ? nvs_flash_init() : nvs;
    }
    if (nvs != ESP_OK) ESP_LOGW(TAG, "Settings storage is not available (%s)", esp_err_to_name(nvs));
    if (nvs == ESP_OK) {
        load_brightness();
        nvs_handle_t handle;  /* older firmware kept the layout in NVS: free that space, the file replaces it */
        if (nvs_open(SETTINGS_NAMESPACE, NVS_READWRITE, &handle) == ESP_OK) {
            if (nvs_erase_key(handle, "layout") == ESP_OK) nvs_commit(handle);
            nvs_close(handle);
        }
    }
    link_store_load();
    (void)wifi_service_init();  /* off until a network is stored; never blocks the boot */
    store_mount();
#ifdef SIM_SDKCONFIG
    if(const char* root=getenv("SIM_DIR")){
        const std::string path=std::string(root)+"/images";
        mkdir(path.c_str(),0755);
        deck_image_store(path);
    }
#else
    esp_vfs_littlefs_conf_t images = {};
    images.base_path="/images";
    images.partition_label="images";
    images.format_if_mount_failed=true;
    if(esp_vfs_littlefs_register(&images)==ESP_OK)deck_image_store(images.base_path);
#endif
    grid_setup();
    layout_restore();
    todo_restore();
    deck_model_set_brightness(s_brightness);
    ui_set_firmware_version(esp_app_get_description()->version);
    ui_set_finger_source(bsp_touch_peak_fingers, bsp_touch_fingers_now);
    (void)time_service_init();

    bsp_display_cfg_t cfg = {};
    cfg.lvgl_port_cfg = ESP_LVGL_PORT_INIT_CONFIG();
    // The PPA and the panel's DMA share DW-GDMA's private interrupt group: keep LVGL on core 0 with them.
    cfg.lvgl_port_cfg.task_affinity = 0;
    /* Two 64-line draw buffers of the landscape screen (160 KB each) in internal RAM: LVGL draws the next stripe while
     * the last one is copied into the back frame buffer. Internal RAM, not PSRAM: the CPU draws several times faster
     * there, and the PPA reads it about 4x faster (22 vs 86 ns a pixel, lvgl/lvgl#9590). 64 lines: half the passes
     * over the widgets of 32, and turned stripes land as 128-byte rows, one PSRAM cache line. frame_pipe tries 48 and
     * then 32 lines if internal RAM is short, and falls back to PSRAM, with a warning, after that. */
    cfg.buffer_size = BSP_SCREEN_W * 64;
    cfg.flags.buff_dma = true;
    cfg.flags.buff_spiram = false;
    cfg.lvgl_port_cfg.task_stack = 65536;
    cfg.lvgl_port_cfg.task_stack_caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;

    bsp_display_set_initial_rotation(s_rotation);
    lv_display_t *display = bsp_display_start_with_config(&cfg);
    /* No screen: a fresh update that has not been confirmed restarts, so the bootloader can roll it back in case the
     * update broke the screen. Otherwise the panel runs headless (the ribbon is out or loose), and the host link
     * stays up for tests and for new firmware instead of restarting in a loop. */
    esp_ota_img_states_t image_state = ESP_OTA_IMG_UNDEFINED;
    const bool on_probation = esp_ota_get_state_partition(esp_ota_get_running_partition(), &image_state) == ESP_OK &&
                              image_state == ESP_OTA_IMG_PENDING_VERIFY;
    if (!display || (bsp_display_headless() && on_probation)) {
        /* Returning would leave the panel silent on USB until a power cycle, with no console for an OTA fix. */
        ESP_LOGE(TAG, "Display init failed; restarting");
        vTaskDelay(pdMS_TO_TICKS(2000));
        esp_restart();
    }


    bool ui_loaded = false;
    for (int attempt = 0; attempt < 20; ++attempt) {
        if (!bsp_display_lock(pdMS_TO_TICKS(100))) {
            vTaskDelay(pdMS_TO_TICKS(25));
            continue;
        }
        // Build the original application on the LVGL owner's 64 KiB stack.
        // app_main retains its small housekeeping stack and never builds widgets.
        const lv_result_t queued = lv_async_call([](void *) {
            ui_init();
            ui_boot_start();
            lv_refr_now(nullptr);
            s_boot_drawn = true;
            lv_timer_create(lvgl_watchdog, 1000, nullptr);
            lv_display_add_event_cb(lv_display_get_default(), draw_timing, LV_EVENT_RENDER_START, nullptr);
            lv_display_add_event_cb(lv_display_get_default(), draw_timing, LV_EVENT_RENDER_READY, nullptr);
        }, nullptr);
        bsp_display_unlock();
        if (queued != LV_RESULT_OK) {
            vTaskDelay(pdMS_TO_TICKS(25));
            continue;
        }
        ui_loaded = true;
        break;
    }
    if (!ui_loaded) {
        ESP_LOGE(TAG, "LVGL lock failed; UI not loaded");
    }

    /* The BSP intentionally initializes PWM at 0% and requires applications
     * to enable the backlight. Touch and USB can otherwise keep working while
     * the physical panel looks completely black. */
    /* Lit any sooner, the panel flashes LVGL's default screen: wait for the boot screen's first frame, 2 s at most. */
    for (int wait = 0; ui_loaded && wait < 200 && !s_boot_drawn; ++wait) vTaskDelay(pdMS_TO_TICKS(10));
    if (const esp_err_t err = set_backlight(s_brightness); err != ESP_OK)
        ESP_LOGW(TAG, "Backlight not set: %s", esp_err_to_name(err));  /* the panel still runs dark */

    ESP_LOGI(TAG, "Tessera UI running");
    /* Above LVGL's drawing threads (CONFIG_LV_DRAW_THREAD_PRIO, 3), on Core 1 so USB replies and heartbeats never
     * preempt LVGL's pacer or frame loop on Core 0, while key presses still reach the PC at once. */
    constexpr UBaseType_t CONSOLE_TASK_PRIORITY = 5;
    if (xTaskCreatePinnedToCore(usb_console_task, "ad_usb_console", 24576, nullptr, CONSOLE_TASK_PRIORITY, nullptr, 1) != pdPASS)
        ESP_LOGW(TAG, "USB console unavailable");

    /* Returning ends the main task and gives its 10 KB stack back: internal RAM that starting Wi-Fi needs. */
}
