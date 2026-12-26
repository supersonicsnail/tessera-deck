#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <iterator>
#include <new>
#include <string>
#include <vector>
#include <sys/stat.h>
#include <unistd.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "bsp/display.h"
#include "bsp/esp-bsp.h"
#include "cJSON.h"
#include "driver/uart.h"
#include "driver/uart_vfs.h"
#include "esp_app_desc.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_littlefs.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "lvgl.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "psa/crypto.h"
#include "sdkconfig.h"

#include "deck_images.h"
#include "frame_bench.h"
#include "hex.h"
#include "nvs_keep.h"
#include "protocol_version.h"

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

static void load_settings(void)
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

/* The level is applied at once but written to NVS at most once per BRIGHTNESS_SAVE_INTERVAL_US: a port writer
 * looping AD_BRIGHTNESS 10/11 would otherwise commit on every line and wear out the small NVS partition. */
static constexpr int64_t BRIGHTNESS_SAVE_INTERVAL_US = 60LL * 1000000;
static int s_brightness_pending = 0;  /* 0 while nothing waits to be saved */
static int64_t s_brightness_saved_at = -BRIGHTNESS_SAVE_INTERVAL_US;

static void brightness_flush_if_due(void)
{
    if (s_brightness_pending == 0) return;
    const int64_t now = esp_timer_get_time();
    if (now - s_brightness_saved_at < BRIGHTNESS_SAVE_INTERVAL_US) return;
    s_brightness_saved_at = now;
    nvs_keep_u8(SETTINGS_NAMESPACE, "brightness", static_cast<uint8_t>(s_brightness_pending));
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

static void light_panel(void)
{
    deck_model_set_dimmed(false);
    (void)bsp_display_set_panel_on(true);
    bsp_display_brightness_fade(s_brightness, BSP_BRIGHTNESS_FADE_MS);
}

static void presence_return(void)
{
    s_presence = PRESENCE_HERE;
    deck_model_set_ambient("");
    deck_model_request_screen(DECK_SCREEN_DECK);
    light_panel();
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
            bsp_display_brightness_fade(s_away_lit, BSP_BRIGHTNESS_AWAY_FADE_MS);
        }
        if (now >= s_presence_dark_at) {
            s_presence = PRESENCE_DARK;
            deck_model_request_screen(DECK_SCREEN_AMBIENT);  /* a touch may have left the clock for the keys */
            bsp_display_brightness_fade(0, BSP_BRIGHTNESS_AWAY_FADE_MS);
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

/* Before the host set the clock it is 1970. */
static bool clock_was_set(time_t when) { return when > 1600000000; }

/* Writes a whole file under a temporary name; the caller renames it into place, so a power cut leaves the old one. */
static bool write_temp(const char *path, const char *data, size_t size)
{
    FILE *file = fopen(path, "wb");
    if (!file) return false;
    bool ok = fwrite(data, 1, size, file) == size;
    ok = fclose(file) == 0 && ok;
    if (!ok) unlink(path);
    return ok;
}

/* The file's text, or "" when it is missing, empty or over `max` bytes. */
static std::string read_text(const char *path, size_t max)
{
    FILE *file = fopen(path, "rb");
    if (!file) return {};
    std::string text(max + 1, '\0');
    const size_t size = fread(text.data(), 1, max + 1, file);
    fclose(file);
    text.resize(size > max ? 0 : size);
    return text;
}

static bool layout_write(const std::string &json)
{
    if (!write_temp(LAYOUT_TEMP, json.data(), json.size())) return false;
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
        const time_t now = time(nullptr);
        s_layout_saved_unix = clock_was_set(now) ? now : 0;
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
    const std::string json = read_text(path, LAYOUT_MAX);
    if (json.empty()) return false;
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
    for (int i = 0; i < count; ++i) deck_image_restore(buttons[i].icon);
    struct stat info = {};
    if (stat(path, &info) == 0 && clock_was_set(info.st_mtime)) s_layout_saved_unix = info.st_mtime;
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
    deck_model_offer_grids(offered, std::size(offered));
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
    if (json && strlen(json) <= TODO_FILE_MAX && write_temp(TODO_TEMP, json, strlen(json))) {
        unlink(TODO_FILE);
        ok = rename(TODO_TEMP, TODO_FILE) == 0;
        if (!ok) unlink(TODO_TEMP);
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
    const std::string json = read_text(TODO_FILE, TODO_FILE_MAX);
    if (json.empty()) return;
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
    uint32_t session = 0;  /* who sends it (host_link_source_session) */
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

/* Another link must not continue, or by a wrong piece end, the update this one is sending. */
static bool ota_ours(void) { return s_ota.active && s_ota.session == host_link_source_session(); }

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
    if (sscanf(args, "%u %64s %c", &size, digest, &extra) != 2 || strlen(digest) != 64 ||
        !hex_decode(digest, s_ota.sha, sizeof(s_ota.sha))) return ota_reply("AD_OTA_BEGIN", "FAIL usage");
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
    s_ota.session = host_link_source_session();
    s_ota.active = true;
    ESP_LOGI(TAG, "receiving %u bytes of firmware into %s", size, s_ota.slot->label);
    ota_reply("AD_OTA_BEGIN", "OK");
}

static void ota_data_failed(const char *result)
{
    ota_abort();
    ota_reply("AD_OTA_DATA", result);
}

/* Writes the next bytes of the image; acknowledged after each piece (`ack_all`) or every OTA_ACK_BYTES. */
static void ota_write(const uint8_t *data, size_t length, bool ack_all)
{
    if (!length || s_ota.received + length > s_ota.size) return ota_data_failed("FAIL too_long");
    if (esp_ota_write(s_ota.handle, data, length) != ESP_OK ||
        psa_hash_update(&s_ota.hash, data, length) != PSA_SUCCESS) return ota_data_failed("FAIL write");
    s_ota.received += length;
    if (!ack_all && s_ota.received % OTA_ACK_BYTES && s_ota.received != s_ota.size) return;
    link_printf("AD_OTA_DATA OK %u\n", static_cast<unsigned>(s_ota.received));
    host_link_flush();
}

/* The bytes of one AD_OTA_BIN piece (Wi-Fi binary transfer); answered after every piece. */
static void ota_bytes(unsigned long offset, const uint8_t *data, size_t length)
{
    if (!ota_ours()) return ota_reply("AD_OTA_DATA", "FAIL not_started");
    if (offset != s_ota.received) return ota_data_failed("FAIL offset");
    ota_write(data, length, true);
}

static void ota_data(const char *args)
{
    if (!ota_ours()) return ota_reply("AD_OTA_DATA", "FAIL not_started");
    char *end = nullptr;
    const unsigned long offset = strtoul(args, &end, 10);
    if (end == args || *end != ' ') return ota_data_failed("FAIL usage");
    if (offset != s_ota.received) return ota_data_failed("FAIL offset");
    const char *hex = end + 1;
    const size_t digits = strlen(hex);
    uint8_t chunk[OTA_CHUNK];
    if (!digits || digits % 2 || digits / 2 > sizeof(chunk) || !hex_decode(hex, chunk, digits / 2))
        return ota_data_failed("FAIL data");
    ota_write(chunk, digits / 2, false);
}

static void ota_end(void)
{
    if (!ota_ours()) return ota_reply("AD_OTA_END", "FAIL incomplete");
    if (s_ota.received != s_ota.size) { ota_abort(); return ota_reply("AD_OTA_END", "FAIL incomplete"); }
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

static void ota_command(const char *line)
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

/* ---- the console: the line protocol with the host (docs/PROTOCOL.md), over USB and Wi-Fi (link/host_link.h) ---- */

/* The most bytes one binary piece (AD_IMG_BIN, AD_OTA_BIN) may carry, and how long the rest of one may take. */
#define BIN_PIECE_MAX 16384
#define BIN_STALL_US (2LL * 1000000)
/* How long half a line may keep the other links waiting. Pulling the USB cable or a restarting PC leaves a stray byte. */
#define LINE_STALL_US (1LL * 1000000)

/* The chunked layout push: AD_CFG_BEGIN, AD_CFG_DATA..., AD_CFG_END. */
static struct {
    char *text;  /* LAYOUT_MAX + 1 bytes of PSRAM */
    size_t length;
    bool active, too_big;
    int step;    /* -1 or +1: the push is a page kept ahead, not the one to show */
    uint32_t session;  /* who sends it (host_link_source_session) */
} s_push;

static uint32_t s_image_session;  /* who began the image upload in progress */

/* A binary piece (docs/WIFI.md, binary transfer): "AD_IMG_BIN <offset> <length>" or "AD_OTA_BIN …", then exactly
 * <length> raw bytes from the same source. They are collected here between reads, so the loop never blocks. */
enum BinKind { BIN_IMAGE, BIN_FIRMWARE, BIN_REFUSED /* the bytes are read and dropped */ };
static struct {
    uint8_t *data;  /* BIN_PIECE_MAX bytes of PSRAM */
    size_t left, got;
    unsigned long offset;
    BinKind kind;
    int64_t heard;
} s_bin;

/* Parse "<digits>" within [low, high]; returns false for anything else. */
static bool parse_percent(const char *text, long low, long high, int *out)
{
    char *end = nullptr;
    long value = strtol(text, &end, 10);
    if (end == text || *end != '\0' || value < low || value > high) return false;
    *out = static_cast<int>(value);
    return true;
}

static void send_info(void)
{
    cJSON *reply = cJSON_CreateObject();
    const auto text = [reply](const char *name, const char *value) { cJSON_AddStringToObject(reply, name, value); };
    const auto number = [reply](const char *name, double value) { cJSON_AddNumberToObject(reply, name, value); };
    static const uint32_t boot_id = esp_random();
    const deck_grid_t grid = deck_model_grid();
    text("type", "info");
    text("boardId", BOARD_ID);
    text("firmwareVersion", esp_app_get_description()->version);
    number("bootId", boot_id);
    number("protocol", TESSERA_PROTOCOL);
    number("cols", grid.cols);
    number("rows", grid.rows);
    deck_grid_t offered[DECK_GRIDS_MAX];
    const int offered_count = deck_model_grids(offered, DECK_GRIDS_MAX);
    cJSON *grids = cJSON_AddArrayToObject(reply, "grids");
    for (int i = 0; i < offered_count; ++i) {
        const int pair[] = {offered[i].cols, offered[i].rows};
        cJSON_AddItemToArray(grids, cJSON_CreateIntArray(pair, 2));
    }
    number("uptime", esp_timer_get_time() / 1000000);
    number("heap", heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    number("psramFree", heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    number("w", BSP_SCREEN_W);  /* the screen as the UI sees it (landscape) */
    number("h", BSP_SCREEN_H);
    number("rotation", s_rotation);
    number("imgCache", deck_image_cache_limit());
    text("reset", reset_reason_name());
    number("ota", 1);
    number("imgAck", 1);  /* "AD_IMG_BEGIN <id> <bytes> <crc> ack", see deck_images.cpp */
    number("bin", BIN_PIECE_MAX);  /* AD_IMG_BIN / AD_OTA_BIN pieces up to this size */
    number("quick", 1);
    number("notify", 1);  /* shows AD_NOTIFY as a banner; older firmware gets a Windows notification */
    number("statsMax", DECK_STATS_MAX);  /* readings on the status screen; a host that finds none sends 8 */
    /* Sizes the host would otherwise assume (docs/GRID.md). */
    number("layoutMax", LAYOUT_MAX);
    number("imgSize", deck_image_size(grid.cols));
    number("imgHas", 1);
    number("imgBpp", 3);
    number("couch", 1);
    number("railMax", DECK_RAIL_MAX);
    number("fadersMax", DECK_FADERS_MAX);
    number("t3Max", DECK_T3_MAX);  /* the T3 screen; the host sends AD_T3 only to a panel that has it */
    number("discordMax", DECK_DISCORD_MAX);
    number("spotifyRows", DECK_SPOTIFY_ROWS);
    number("todoMax", DECK_TODO_MAX);  /* the to-do screen: AD_TODO, and "todo" on the rail */
    number("ahead", 1);  /* takes the pages either side ahead (AD_CFG_BEGIN -1/+1): swipes follow the finger */
    link_add_info(reply);  /* protocol 6: wifi, link, devices, linkPort (docs/WIFI.md) */
    number("layoutSaved", static_cast<double>(s_layout_saved_unix.load()));
    number("draws", s_draws.exchange(0));
    number("drawMaxMs", s_draw_max_us.exchange(0) / 1000.0);
    if (bsp_display_headless()) number("screen", 0);  /* no screen answered at start */
    app_confirm();  /* the host can talk to this firmware: keep it */
    link_print_json(reply);
}

static void json_request(const char *line)
{
    cJSON *request = cJSON_Parse(line);
    const cJSON *cmd = cJSON_GetObjectItemCaseSensitive(request, "cmd");
    if (cJSON_IsString(cmd) && !strcmp(cmd->valuestring, "get_info")) send_info();
    cJSON_Delete(request);
}

static bool show_view(const char *wanted)
{
    static const char *const names[] = {"keys", "t3", "mixer", "status", "todo", "discord", "spotify", "couch"};
    if (!strcmp(wanted, "agents")) wanted = "t3";  /* an older host's name for the T3 screen */
    for (int view = 0; view < static_cast<int>(std::size(names)); ++view) {
        if (strcmp(wanted, names[view])) continue;
        deck_model_request_view(view);
        return true;
    }
    return false;
}

static bool set_context(const char *json)
{
    cJSON *context = cJSON_Parse(json);
    const cJSON *profile = cJSON_GetObjectItemCaseSensitive(context, "profile");
    const cJSON *page = cJSON_GetObjectItemCaseSensitive(context, "page");
    const bool valid = cJSON_IsString(profile) && cJSON_IsString(page);
    /* The page a swipe has just left was sent before the host heard of the swipe: accepted, not shown. */
    if (valid && !deck_model_page_left(page->valuestring)) {
        deck_model_page_acknowledged(page->valuestring);
        if (strcmp(profile->valuestring, deck_model_context().profile) != 0) deck_model_clear_neighbours();
        const auto whole = [context](const char *name) {  /* the swipe positions; absent or odd means 0 */
            const cJSON *item = cJSON_GetObjectItemCaseSensitive(context, name);
            return cJSON_IsNumber(item) && item->valuedouble >= 0 && item->valuedouble <= 255 ? item->valueint : 0;
        };
        deck_model_set_context_at(profile->valuestring, page->valuestring,
                                  cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(context, "canBack")), whole("pageNo"),
                                  whole("pages"), whole("profileNo"), whole("profiles"));
    }
    cJSON_Delete(context);
    return valid;
}

/* The host confirms a key action: "ok|alert <id>". */
static bool key_feedback(const char *args)
{
    char kind[8] = {};
    int id = 0;
    if (sscanf(args, "%7s %d", kind, &id) != 2 || id <= 0) return false;
    deck_model_request_feedback(id, strcmp(kind, "alert") == 0 ? DECK_FEEDBACK_ALERT : DECK_FEEDBACK_OK);
    return true;
}

/* "22:00 07:00 30": night hours the panel applies by itself while no computer is there; or "off". */
static bool set_night(const char *args)
{
    if (!strcmp(args, "off")) {
        time_service_set_night(0, 0, 30);
        return true;
    }
    int from_h = 0, from_m = 0, to_h = 0, to_m = 0, level = 0;
    if (sscanf(args, "%2d:%2d %2d:%2d %3d", &from_h, &from_m, &to_h, &to_m, &level) != 5 ||
        from_h < 0 || from_h >= 24 || to_h < 0 || to_h >= 24 || from_m < 0 || from_m >= 60 ||
        to_m < 0 || to_m >= 60 || level < 1 || level > 100) return false;
    time_service_set_night(from_h * 60 + from_m, to_h * 60 + to_m, level);
    return true;
}

/* Local PC time "YYYY-MM-DDTHH:MM:SS": the clock works without Wi-Fi. Then optionally " 12h" or " 24h", and the
 * computer's offset from UTC in minutes (" +330"). */
static bool set_time(const char *args)
{
    int year = 0, month = 0, day = 0, hour = 0, minute = 0, second = 0;
    if (sscanf(args, "%4d-%2d-%2dT%2d:%2d:%2d", &year, &month, &day, &hour, &minute, &second) != 6) return false;
    char hours[4] = "";
    int offset = TIME_OFFSET_UNKNOWN;
    if (const char *rest = strchr(args, ' ')) {
        char sign = 0;
        int minutes = 0;
        const int got = sscanf(rest, " %3s %c%d", hours, &sign, &minutes);
        if (got == 3 && (sign == '+' || sign == '-')) offset = sign == '-' ? -minutes : minutes;
    }
    if (!time_service_set_from_host(year, month, day, hour, minute, second, offset)) return false;
    if (!strcmp(hours, "12h") || !strcmp(hours, "24h")) time_service_set_12h(hours[0] == '1');
    return true;
}

/* With -1 or +1: the page before or after the one shown, kept for a swipe (deck_model_set_neighbour). */
static void layout_begin(const char *step)
{
    if (step && strcmp(step, "-1") && strcmp(step, "+1")) return;
    s_push.step = !step ? 0 : *step == '-' ? -1 : 1;
    s_push.session = host_link_source_session();
    s_push.active = true;
    s_push.too_big = false;
    s_push.length = 0;
    if (s_push.text) s_push.text[0] = '\0';
    link_printf("AD_CFG_BEGIN OK\n");
}

static void layout_data(const char *chunk)
{
    if (!s_push.active || s_push.session != host_link_source_session()) return;
    const size_t size = strlen(chunk);
    if (!s_push.text || s_push.length + size > LAYOUT_MAX) {
        s_push.active = false;
        s_push.too_big = true;  /* answered once, at AD_CFG_END, so the host gets exactly one reply */
        return;
    }
    memcpy(s_push.text + s_push.length, chunk, size + 1);
    s_push.length += size;
}

/* The page's name (the host adds it from protocol "ahead" on): for a page kept ahead, and to drop a push of the page a
 * swipe just left, which can cross the swipe on the link. */
struct PushedPage {
    char name[DECK_CONTEXT_TEXT_MAX + 1] = "";
    char of[DECK_CONTEXT_TEXT_MAX + 1] = "";  /* the page it is beside */
    bool none = false;                        /* no page that way */
};

static PushedPage pushed_page(const char *json)
{
    PushedPage page;
    cJSON *root = cJSON_Parse(json);
    const cJSON *name = cJSON_GetObjectItemCaseSensitive(root, "page");
    const cJSON *of = cJSON_GetObjectItemCaseSensitive(root, "of");
    if (cJSON_IsString(name)) snprintf(page.name, sizeof(page.name), "%s", name->valuestring);
    if (cJSON_IsString(of)) snprintf(page.of, sizeof(page.of), "%s", of->valuestring);
    page.none = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "none"));
    cJSON_Delete(root);
    return page;
}

/* Shows the pushed keys; false when the model refuses them. */
static bool layout_show(const PushedPage &page, const deck_button_t *buttons, int count)
{
    if (page.name[0]) {
        /* Another page than the one shown, not by a swipe: the pages kept either side were the old page's. */
        if (!deck_model_page_left(page.name) && strcmp(page.name, deck_model_context().page) != 0)
            deck_model_clear_neighbours();
        deck_model_page_acknowledged(page.name);
        if (deck_model_page_left(page.name)) return true;  /* a swipe has just left it: the host is moving on */
    }
    if (!deck_model_replace_buttons(buttons, count)) return false;
    ESP_LOGI(TAG, "deck reprogrammed over USB: %d buttons", count);
    layout_remember(s_push.text);
    std::vector<std::string> icons;
    for (int n = 0; n < count; ++n) icons.emplace_back(buttons[n].icon);
    deck_image_keep(icons);  /* trims the image cache as the host trims its record of it */
    return true;
}

static void layout_end(const char *)
{
    if (s_push.session != host_link_source_session()) {  /* another link's push goes on */
        link_printf("AD_CFG_END INVALID\n");
        return;
    }
    const bool complete = s_push.active && s_push.text, too_big = s_push.too_big;
    s_push.active = s_push.too_big = false;
    s_push.length = 0;
    if (!complete) {
        if (too_big) link_printf("AD_CFG_END TOO_BIG %u\n", static_cast<unsigned>(LAYOUT_MAX));
        else link_printf("AD_CFG_END INVALID\n");
        return;
    }
    const deck_grid_t grid = deck_model_grid();
    deck_button_t buttons[DECK_MAX_BUTTONS];
    int count = 0;
    const deck_layout_result_t parsed =
        deck_model_layout_from_json(s_push.text, &grid, buttons, DECK_MAX_BUTTONS, &count, nullptr);
    const PushedPage page = pushed_page(s_push.text);
    if (s_push.step && page.of[0] && strcmp(page.of, deck_model_context().page) != 0) {
        link_printf("AD_CFG_END OK 0\n");  /* beside a page no longer shown (a swipe crossed it): dropped */
    } else if (s_push.step && page.none) {
        deck_model_set_neighbour(s_push.step, nullptr, -1, "");
        link_printf("AD_CFG_END OK 0\n");
    } else if (parsed == DECK_LAYOUT_OTHER_GRID) {
        link_printf("AD_CFG_END GRID %dx%d\n", grid.cols, grid.rows);  /* the host reads get_info again */
    } else if (parsed == DECK_LAYOUT_OK && s_push.step) {
        deck_model_set_neighbour(s_push.step, buttons, count, page.name);
        link_printf("AD_CFG_END OK %d\n", count);
    } else if (parsed == DECK_LAYOUT_OK && layout_show(page, buttons, count)) {
        link_printf("AD_CFG_END OK %d\n", count);
    } else {
        link_printf("AD_CFG_END INVALID\n");
    }
}

static void t3_tile(const char *args)
{
    if (!deck_model_t3_tile_from_json(args)) link_printf("AD_T3_TILE INVALID\n");
}

/* Switches to one of the board's grids and keeps it; the keys on show are rearranged and redrawn. */
static void set_grid(const char *args)
{
    deck_grid_t grid{};
    if (deck_grid_parse(args, &grid) && deck_model_set_grid(grid)) {
        nvs_keep_u8(SETTINGS_NAMESPACE, GRID_KEY, static_cast<uint8_t>(grid.cols << 4 | grid.rows));
        link_printf("AD_GRID OK %dx%d\n", grid.cols, grid.rows);
    } else {
        link_printf("AD_GRID INVALID\n");
    }
}

/* Simulate a key press from the host (deck testing over USB). */
static void press_key(const char *id)
{
    link_printf("AD_PRESS %s\n", deck_model_record_press(atoi(id)) ? "OK" : "UNKNOWN");
}

static void show_screen(const char *name)
{
    const bool deck = !strcmp(name, "deck");
    if (!deck && strcmp(name, "ambient")) return;
    deck_model_request_screen(deck ? DECK_SCREEN_DECK : DECK_SCREEN_AMBIENT);
    link_printf("{\"type\":\"screen\",\"queued\":true}\n");
}

static void set_output(const char *name) { deck_model_set_endpoint(false, name); }
static void set_input(const char *name) { deck_model_set_endpoint(true, name); }

static void set_ambient(const char *text)
{
    deck_model_set_ambient(text ? text : "");
    link_printf("AD_AMBIENT OK\n");
}

static void set_brightness(const char *args)
{
    int level = 0;
    if (!parse_percent(args, 1, 100, &level)) {
        link_printf("AD_BRIGHTNESS INVALID\n");
        return;
    }
    s_brightness = s_brightness_pending = level;
    deck_model_set_brightness(level);
    deck_model_set_dimmed(false);
    const esp_err_t result = bsp_display_brightness_fade(level, BSP_BRIGHTNESS_FADE_MS);
    link_printf("AD_BRIGHTNESS %s %d\n", result == ESP_OK ? "OK" : "FAILED", level);
}

static esp_err_t rotate(int degrees)
{
    if (degrees == s_rotation) return ESP_OK;
    if (!bsp_display_lock(500)) return ESP_ERR_TIMEOUT;
    ui_rotation_changed();
    const esp_err_t result = bsp_display_set_rotation(degrees);
    bsp_display_unlock();
    if (result == ESP_OK) {
        s_rotation = degrees;
        nvs_keep_i16(SETTINGS_NAMESPACE, "rotation", static_cast<int16_t>(degrees));
    }
    return result;
}

static void set_rotation(const char *args)
{
    const int degrees = !strcmp(args, "90") ? 90 : !strcmp(args, "270") ? 270 : 0;
    if (!degrees) {
        link_printf("AD_ROTATION INVALID\n");
        return;
    }
    const esp_err_t result = rotate(degrees);
    link_printf("AD_ROTATION %s %d\n", result == ESP_OK ? "OK" : "FAILED", s_rotation);
}

static void lock_panel(const char *args)
{
    if (strcmp(args, "1") && strcmp(args, "0")) return;
    deck_model_set_locked(*args == '1');
    link_printf("AD_PANEL_LOCK OK %s\n", args);
}

static void dim_display(const char *args)
{
    int level = 0;
    if (!parse_percent(args, 0, 100, &level)) {
        link_printf("AD_DISPLAY_DIM INVALID\n");
        return;
    }
    const esp_err_t result = bsp_display_brightness_set(level);
    if (result == ESP_OK) deck_model_set_dimmed(true);
    link_printf("AD_DISPLAY_DIM %s %d\n", result == ESP_OK ? "OK" : "FAILED", level);
}

/* The host sends this with every page and every key's feedback. Only a dimmed panel needs the full redraw: on an awake
 * one it drew the whole screen twice more on each page change. */
static void wake_display(const char *)
{
    const bool was_dimmed = deck_model_dimmed();
    (void)bsp_display_set_panel_on(true);
    const esp_err_t result = bsp_display_brightness_fade(s_brightness, BSP_BRIGHTNESS_FADE_MS);
    deck_model_set_dimmed(false);
    bool queued = false;
    if (result == ESP_OK && was_dimmed && bsp_display_lock(200)) {
        queued = lv_async_call([](void *) {
            if (lv_screen_active()) lv_obj_invalidate(lv_screen_active());
        }, nullptr) == LV_RESULT_OK;
        bsp_display_unlock();
    }
    link_printf("AD_DISPLAY_WAKE %s %s\n", esp_err_to_name(result), queued ? "QUEUED" : "NO_REDRAW");
}

/* "<NAME> <arguments>", answered "<NAME> OK" or "<NAME> INVALID". */
static const struct {
    const char *name;
    bool (*apply)(const char *args);
} CHECKED_COMMANDS[] = {
    {"AD_T3", deck_model_t3_from_json},
    {"AD_T3_DETAIL", deck_model_t3_detail_from_json},
    {"AD_T3_TEXT", deck_model_t3_text_from_json},
    {"AD_TODO", deck_model_todo_from_json},
    {"AD_RAIL", deck_model_rail_from_json},
    {"AD_VIEW", show_view},
    {"AD_SPOTIFY_NOW", deck_model_spotify_now_from_json},
    {"AD_SPOTIFY_LIST", deck_model_spotify_list_from_json},
    {"AD_DISCORD", deck_model_discord_from_json},
    {"AD_MIXER", deck_model_faders_from_json},
    {"AD_STATS", deck_model_stats_from_json},
    {"AD_CONTEXT", set_context},
    {"AD_FEEDBACK", key_feedback},
    {"AD_NOTIFY", deck_model_notice_from_line},
    {"AD_NIGHT", set_night},
    {"AD_TIME", set_time},
};

/* Commands that write their own answer, if any. */
enum CommandArgs { ARGS_NONE, ARGS_NEEDED, ARGS_OPTIONAL /* nullptr without them */ };
static const struct {
    const char *name;
    CommandArgs args;
    void (*run)(const char *args);
} COMMANDS[] = {
    {"AD_T3_TILE", ARGS_NEEDED, t3_tile},
    {"AD_CFG_BEGIN", ARGS_OPTIONAL, layout_begin},
    {"AD_CFG_DATA", ARGS_NEEDED, layout_data},
    {"AD_CFG_END", ARGS_NONE, layout_end},
    {"AD_GRID", ARGS_NEEDED, set_grid},
    {"AD_PRESS", ARGS_NEEDED, press_key},
    {"AD_SCREEN", ARGS_NEEDED, show_screen},
    {"AD_OUTPUT", ARGS_NEEDED, set_output},
    {"AD_INPUT", ARGS_NEEDED, set_input},
    {"AD_AMBIENT", ARGS_OPTIONAL, set_ambient},
    {"AD_BRIGHTNESS", ARGS_NEEDED, set_brightness},
    {"AD_ROTATION", ARGS_NEEDED, set_rotation},
    {"AD_PANEL_LOCK", ARGS_NEEDED, lock_panel},
    {"AD_DISPLAY_DIM", ARGS_NEEDED, dim_display},
    {"AD_DISPLAY_WAKE", ARGS_NONE, wake_display},
};

/* An unknown command, or a known one without the arguments it needs, gets no answer. */
static void deck_command(const char *line)
{
    const size_t length = strcspn(line, " ");
    const char *const args = line[length] ? line + length + 1 : nullptr;
    const auto named = [line, length](const char *name) { return strlen(name) == length && !memcmp(line, name, length); };
    for (const auto &command : CHECKED_COMMANDS) {
        if (!args || !named(command.name)) continue;
        link_printf("%s %s\n", command.name, command.apply(args) ? "OK" : "INVALID");
        return;
    }
    for (const auto &command : COMMANDS) {
        if (!named(command.name)) continue;
        if (command.args == ARGS_OPTIONAL || (command.args == ARGS_NEEDED) == (args != nullptr)) command.run(args);
        return;
    }
}

/* A device that may not send this line; a server device may only drive the T3 screen (docs/WIFI.md, roles). */
static void deny(const char *line)
{
    link_printf("%.*s DENIED\n", static_cast<int>(strcspn(line, " ")), line);
    host_link_flush();
}

static void bin_failed(bool firmware, const char *reason)
{
    if (firmware) {
        ota_abort();
        link_printf("AD_OTA_DATA FAIL %s\n", reason);
    } else {
        link_printf("AD_IMG_DATA INVALID\n");
    }
    host_link_flush();
}

/* A binary piece follows this line: its bytes are taken before anything else can read them as lines. */
static bool bin_begin(const char *line, bool allowed)
{
    const bool firmware = !strncmp(line, "AD_OTA_BIN ", 11);
    if (!firmware && strncmp(line, "AD_IMG_BIN ", 11)) return false;
    unsigned long offset = 0, length = 0;
    char extra = 0;
    if (sscanf(line + 11, "%lu %lu %c", &offset, &length, &extra) != 2 || length < 1 || length > BIN_PIECE_MAX || !s_bin.data) {
        if (!allowed) deny(line);
        else if (firmware && !ota_ours()) ota_reply("AD_OTA_DATA", "FAIL not_started");
        else bin_failed(firmware, "usage");  /* the length is unknown, so nothing can be skipped: refuse the upload */
        return true;
    }
    s_bin.kind = !allowed ? BIN_REFUSED : firmware ? BIN_FIRMWARE : BIN_IMAGE;
    s_bin.offset = offset;
    s_bin.left = length;
    s_bin.got = 0;
    s_bin.heard = esp_timer_get_time();
    if (!allowed) deny(line);
    return true;
}

/* Takes the piece's bytes out of what was read, and handles the piece when it is whole. Returns how many it took. */
static int bin_take(const uint8_t *data, size_t size)
{
    const size_t take = std::min(s_bin.left, size);
    if (s_bin.kind != BIN_REFUSED) memcpy(s_bin.data + s_bin.got, data, take);
    s_bin.got += take;
    s_bin.left -= take;
    if (s_bin.left) return static_cast<int>(take);
    if (s_bin.kind == BIN_FIRMWARE) {
        ota_bytes(s_bin.offset, s_bin.data, s_bin.got);
    } else if (s_bin.kind == BIN_IMAGE) {
        std::string reply = "AD_IMG_DATA INVALID";
        if (s_image_session == host_link_source_session())
            deck_image_bytes(static_cast<unsigned>(s_bin.offset), s_bin.data, s_bin.got, reply);
        link_printf("%s\n", reply.c_str());
        host_link_flush();
    }
    return static_cast<int>(take);
}

/* The rest of a piece never came: lines are read again, and the upload is refused. */
static void bin_stalled(void)
{
    s_bin.left = 0;
    if (s_bin.kind == BIN_REFUSED) return;  /* answered when it began */
    if (s_bin.kind == BIN_FIRMWARE && !ota_ours()) return ota_reply("AD_OTA_DATA", "FAIL not_started");
    if (s_bin.kind == BIN_IMAGE && s_image_session == host_link_source_session()) deck_image_cancel();
    bin_failed(s_bin.kind == BIN_FIRMWARE, "stalled");
}

/* AD_IMG_*; false when the line is something else. */
static bool image_line(const char *line)
{
    std::string reply;
    const bool data = !strncmp(line, "AD_IMG_DATA ", 12);
    if ((data || !strcmp(line, "AD_IMG_END")) && s_image_session != host_link_source_session())
        reply = data ? "AD_IMG_DATA INVALID" : "AD_IMG_END INVALID";  /* another link's upload goes on */
    else if (!deck_image_command(line, reply)) return false;
    if (!strncmp(line, "AD_IMG_BEGIN ", 13)) s_image_session = host_link_source_session();
    if (!reply.empty()) link_printf("%s\n", reply.c_str());
    return true;
}

/* An upload whose sender's connection ended: nobody else can finish it, and it holds flash or PSRAM. */
static void drop_orphaned_uploads(void)
{
    if (s_push.active && !host_link_session_live(s_push.session)) s_push.active = false;
    if (s_ota.active && !host_link_session_live(s_ota.session)) {
        ESP_LOGW(TAG, "the firmware update stopped: its sender disconnected");
        ota_abort();
    }
    if (!host_link_session_live(s_image_session)) {
        deck_image_cancel();
        s_image_session = 0;
    }
}

static void console_line(const char *line)
{
    if (!host_link_session_live(host_link_source_session())) return;  /* forgotten or disconnected since it sent this */
    const bool allowed = host_link_allowed(line);
    if (allowed) host_link_note_line(line);  /* a refused line changes nothing, not even who gets the touches */
    if (host_link_source_is_pc()) deck_model_note_host();  /* the Zima server is not the PC */
    if (bin_begin(line, allowed)) return;
    if (!allowed) return deny(line);
    if (link_command(line) || frame_bench_command(line)) {
        /* answered there */
    } else if (!strncmp(line, "AD_OTA_", 7)) {
        ota_command(line);
    } else if (image_line(line)) {
        /* answered there */
    } else if (line[0] == '{') {
        json_request(line);
    } else {
        deck_command(line);
    }
    host_link_flush();
}

/* Stream Deck behaviour: every physical key press is pushed to the connected host immediately as a JSON line. */
static void send_key_events(void)
{
    static int sent = 0;
    if (deck_model_last_event_id() <= sent) return;
    deck_event_t events[8];
    const int count = deck_model_events_since(sent, events, 8);
    for (int i = 0; i < count; ++i) {
        cJSON *event = cJSON_CreateObject();
        cJSON_AddStringToObject(event, "type", "deck_event");
        cJSON_AddNumberToObject(event, "id", events[i].id);
        cJSON_AddNumberToObject(event, "button", events[i].button_id);
        cJSON_AddStringToObject(event, "label", events[i].label);
        if (events[i].hold) cJSON_AddTrueToObject(event, "hold");
        link_print_json(event);
        sent = events[i].id;
    }
    host_link_flush_to(HOST_LINK_CONTROL);
}

/* What the panel tells the host by itself: the slider, the touch that left the clock, taps and key presses. */
static void send_touches(void)
{
    /* The about sheet's slider: apply at once, save and tell the host when the finger lifts. */
    int level = 0;
    bool save = false;
    if (deck_model_take_brightness_request(&level, &save)) {
        s_brightness = level;
        if (!deck_model_dimmed()) bsp_display_brightness_set(level);
        if (save) {
            s_brightness_pending = level;
            link_printf("{\"type\":\"brightness\",\"level\":%d}\n", level);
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
    send_key_events();
}

/* Once per read, not once per byte: an image upload is hundreds of KB. */
static void console_housekeeping(void)
{
    static uint32_t wake_seen = deck_model_wake_sequence();
    static bool wifi_busy = false;
    if (!s_app_confirmed && esp_timer_get_time() > 60LL * 1000000) app_confirm();
    /* A touch on the dimmed panel: restore the backlight here and tell the host, which resets its idle timer instead
     * of seeing a key press. An AD_DISPLAY_DIM that was already in the buffer may have dimmed again after the touch:
     * the panel is lit now, so it is not dimmed, or the next tap would only "wake" it. */
    const uint32_t wake = deck_model_wake_sequence();
    const bool woke = wake != wake_seen;
    if (woke) {
        wake_seen = wake;
        light_panel();
        link_printf("{\"type\":\"wake\"}\n");
        host_link_flush_to(HOST_LINK_CONTROL);
    }
    drop_orphaned_uploads();
    presence_tick(woke);
    bsp_display_brightness_tick(esp_timer_get_time());
    layout_flush_if_due();
    todo_flush_if_due();
    brightness_flush_if_due();
    flush_place();
    send_touches();
    /* Power save off while a device is connected over Wi-Fi: modem sleep delays key presses. */
    const bool linked = link_server_online() > 0;
    if (linked != wifi_busy) {
        wifi_busy = linked;
        wifi_service_set_busy(linked);
    }
}

static void usb_console_task(void *)
{
    static uint8_t received[2048];
    int rx_size = 0, rx_at = 0;
    char line[1100];
    size_t used = 0;
    bool overflow = false;
    int64_t line_heard = 0;  /* the last bytes from the source of the line being read */
    s_push.text = static_cast<char *>(heap_caps_calloc(1, LAYOUT_MAX + 1, MALLOC_CAP_SPIRAM));
    s_bin.data = static_cast<uint8_t *>(heap_caps_malloc(BIN_PIECE_MAX, MALLOC_CAP_SPIRAM));
    /* A hung loop restarts the panel (CONFIG_ESP_TASK_WDT_TIMEOUT_S); every read below returns within 5 ms. */
    const bool watched = esp_task_wdt_add(nullptr) == ESP_OK;
    for (;;) {
        if (rx_at >= rx_size) {
            if (watched) esp_task_wdt_reset();
            console_housekeeping();
            rx_size = host_link_read(received, sizeof(received), used == 0 && !overflow && !s_bin.left);
            rx_at = 0;
            if (rx_size == HOST_LINK_GONE) {  /* the session of a half-read line ended: drop that half */
                memset(line, 0, sizeof(line));  /* it may have held a password or a key */
                used = 0;
                overflow = false;
                s_bin.left = 0;
            }
            const int64_t now = esp_timer_get_time();
            if (rx_size <= 0) {
                if (s_bin.left) {
                    if (now - s_bin.heard > BIN_STALL_US) bin_stalled();
                } else if ((used || overflow) && now - line_heard > LINE_STALL_US && host_link_others_waiting()) {
                    memset(line, 0, sizeof(line));
                    used = 0;  /* the rest never came: drop that half, so the next read takes the others */
                    overflow = false;
                }
                continue;
            }
            line_heard = now;
            if (s_bin.left) s_bin.heard = now;
        }
        if (s_bin.left) {
            rx_at += bin_take(received + rx_at, static_cast<size_t>(rx_size - rx_at));
            continue;
        }
        const char ch = static_cast<char>(received[rx_at++]);
        if (ch == '\r') continue;
        if (ch != '\n') {
            if (used + 1 < sizeof(line)) line[used++] = ch;
            else overflow = true;
            continue;
        }
        line[used] = '\0';
        if (used && !overflow) console_line(line);
        memset(line, 0, sizeof(line));  /* it may have held a password or a key */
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
        load_settings();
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
    if (const char *root = getenv("SIM_DIR")) {
        const std::string path = std::string(root) + "/images";
        mkdir(path.c_str(), 0755);
        deck_image_store(path);
    }
#else
    esp_vfs_littlefs_conf_t images = {};
    images.base_path = "/images";
    images.partition_label = "images";
    images.format_if_mount_failed = true;
    if (esp_vfs_littlefs_register(&images) == ESP_OK) deck_image_store(images.base_path);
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
    if (const esp_err_t err = bsp_display_brightness_set(s_brightness); err != ESP_OK)
        ESP_LOGW(TAG, "Backlight not set: %s", esp_err_to_name(err));  /* the panel still runs dark */

    ESP_LOGI(TAG, "Tessera UI running");
    /* Above LVGL's drawing threads (CONFIG_LV_DRAW_THREAD_PRIO, 3), on Core 1 so USB replies and heartbeats never
     * preempt LVGL's pacer or frame loop on Core 0, while key presses still reach the PC at once. */
    constexpr UBaseType_t CONSOLE_TASK_PRIORITY = 5;
    if (xTaskCreatePinnedToCore(usb_console_task, "ad_usb_console", 24576, nullptr, CONSOLE_TASK_PRIORITY, nullptr, 1) != pdPASS)
        ESP_LOGW(TAG, "USB console unavailable");

    /* Returning ends the main task and gives its 10 KB stack back: internal RAM that starting Wi-Fi needs. */
}
