/* The panel's UI: builds the screens (screens.h), and every 10 ms brings what shows up to date with the model. */
#include "ui.h"
#include "screens.h"
#include "time_service.h"
#include <cstdio>

namespace ui {
constexpr uint32_t TickMs = 10; /* a new page from the PC waits for this tick before it is drawn */
constexpr uint32_t RememberMs = 250;
static struct {
    lv_obj_t *time, *meridiem;
} rail_clock;

static void build_clock(lv_obj_t *rail) {
    rail_clock.meridiem = label(rail, "", 54, H - 85, 50, &fq_font_dejavu_16, Muted);
    rail_clock.time = centered(label(rail, "--:--", 0, H - 60, Rail, &fq_font_dejavu_bold_24, Text));
}
static void update_clock() {
    set_text(rail_clock.meridiem, time_service_meridiem());
    set_text(rail_clock.time, time_service_time_text());
}
/* Where you are on the deck, for after a restart. Returns the screen to show. */
static int restore_place() {
    deck_place_t place{};
    deck_model_place(&place);
    restore_t3(place);
    quiet = place.quiet;
    set_todo_page(place.todo_page);
    return place.view < ViewCount ? place.view : static_cast<int>(ViewKeys);
}
static void remember_place() {
    static uint32_t last = 0;
    if (booting() || key_page_moving() || millis() - last < RememberMs) return;
    last = millis();
    deck_place_t place{};
    place.view = static_cast<uint8_t>(view);
    place.todo_page = static_cast<uint8_t>(todo_page());
    place.quiet = quiet;
    remember_t3(place);
    deck_model_set_place(&place);
}
static void take_view_request() {
    const int wanted = deck_model_take_view_request();
    if (wanted < 0) return;
    if (!t3_open_id()[0]) cancel_resume();
    set_view(wanted);
}
static void update(lv_timer_t *) {
    update_tile_cuts();
    update_keys();
    update_rail();
    update_t3();
    take_view_request();
    update_discord();
    update_mixer();
    update_status();
    if (view == ViewSpotify) sync_spotify();
    update_todo();
    animate_keys();
    update_link();
    update_couch();
    update_lock();
    update_ambient();
    update_notice();
    update_drawer();
    remember_place();
    update_clock();
}

/* ---- Touches, before any widget gets them ---- */
static void wake_touch(lv_event_t *event) {
    if (!deck_model_dimmed()) return;
    deck_model_request_wake();
    auto *indev = static_cast<lv_indev_t *>(lv_event_get_target(event));
    lv_indev_stop_processing(indev);
    lv_indev_wait_release(indev);
}
static void touch_started(lv_event_t *event) {
    lv_indev_get_point(static_cast<lv_indev_t *>(lv_event_get_target(event)), &touch_start);
}
static void watch_touches() {
    for (auto *indev = lv_indev_get_next(nullptr); indev; indev = lv_indev_get_next(indev)) {
        lv_indev_add_event_cb(indev, drawer_gesture, LV_EVENT_GESTURE, nullptr);
        lv_indev_add_event_cb(indev, wake_touch, LV_EVENT_PRESSED, nullptr);
        lv_indev_add_event_cb(indev, touch_started, LV_EVENT_PRESSED, nullptr);
    }
}

static void build_screen() {
    screen = lv_obj_create(nullptr);
    flat(screen, Bg);
    bsp_display_cull_children(screen);
    for (auto *&shown : views) {
        shown = clear_box(screen, Rail, 0, W - Rail, H);
        bsp_display_cull_children(shown);
    }
    build_keys_view();
    build_t3_list();
    build_t3_thread();
    build_mixer();
    build_status();
    build_todo();
    build_discord();
    build_spotify();
    build_couch();
    lv_display_t *display = lv_obj_get_display(screen);
    lv_display_register_vsync_event(display, idle_work, nullptr);
    lv_display_add_event_cb(display, picture_invalidated, LV_EVENT_INVALIDATE_AREA, nullptr);
    auto *rail = box(screen, 0, 0, Rail, H, 0, RailBg);
    build_logo(rail);
    build_rail(rail);
    build_clock(rail);
    build_drawer();
    build_ambient();
}
/* Names are user text: a quote or backslash must not break the JSON of the status line. */
static void json_escape(const char *in, char *out, size_t size) {
    size_t n = 0;
    for (; *in && n + 2 < size; ++in) {
        if (*in == '"' || *in == '\\') out[n++] = '\\';
        out[n++] = *in;
    }
    out[n] = '\0';
}
} // namespace ui

using namespace ui;
extern "C" void ui_init(void) {
    init_styles();
    link_subject = lv_subject_create(LV_SUBJECT_TYPE_INT);
    lv_subject_set_int(link_subject, -1);
    lock_subject = lv_subject_create(LV_SUBJECT_TYPE_INT);
    build_screen();
    watch_touches();
    const int last_view = restore_place();
    fill_rail();
    sync_keys_view();
    sync_t3_list();
    sync_faders();
    sync_stats();
    open_todo();
    set_view(last_view);
    update_link();
    lv_screen_load(screen);
    update(nullptr);
    lv_timer_create(update, TickMs, nullptr);
}
extern "C" int ui_debug_visible_text(char *out, size_t size) {
    if (!out || !size) return -1;
    const auto context = deck_model_context();
    char profile[2 * sizeof(context.profile)], page[2 * sizeof(context.page)];
    json_escape(context.profile, profile, sizeof(profile));
    json_escape(context.page, page, sizeof(page));
    auto yes = [](bool v) { return v ? "true" : "false"; };
    const int n =
        snprintf(out, size,
                 "{\"screen\":\"%s\",\"view\":\"%s\",\"buttons\":%d,\"profile\":\"%s\",\"page\":\"%s\",\"canBack\":%s,"
                 "\"pc\":%s,\"weather\":\"%s\",\"t3\":\"%s\",\"quick\":%d,\"quiet\":%d,\"unread\":%d}",
                 deck_model_screen() == DECK_SCREEN_AMBIENT ? "ambient" : "deck", ViewNames[view],
                 deck_model_button_count(), profile, page, yes(context.can_go_back),
                 yes(link_subject && shows_linked()), weather_shown, t3_open_id(), drawer_open(), quiet, unread);
    return n > 0 && n < static_cast<int>(size) ? 0 : -1;
}
extern "C" void ui_set_finger_source(int (*peak)(void), int (*now)(void)) {
    finger_peak = peak;
    finger_now = now;
}
extern "C" void ui_set_firmware_version(const char *version) {
    if (version) snprintf(firmware_version, sizeof(firmware_version), "%s", version);
}
extern "C" void ui_show_view(int index) {
    if (screen) set_view(index);
}
extern "C" void ui_rotation_changed(void) {
    if (!screen) return; /* the UI could not be loaded; the console still answers */
    drop_view_pictures();
    drop_key_pictures();
    redraw_t3_message();
}
