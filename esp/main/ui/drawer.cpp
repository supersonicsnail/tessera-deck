/* Quick settings and the notifications: a sheet over the whole screen, pulled down from the top edge. It is built
 * before boot finishes. The history is bounded and lost at a restart; only the place on the deck and the game mode
 * survive one. */
#include "screens.h"
#include "time_service.h"
#include <cstdio>

namespace ui {
constexpr int Rows = 5;
struct PastEvent {
    char text[DECK_NOTICE_MAX + 1], thread[9], at[12];
};
EXT_RAM_BSS_ATTR static PastEvent events[DECK_NOTICE_HISTORY];
static struct {
    lv_obj_t *rows[Rows], *position, *empty;
    int count = 0, page = 0, unread_t3 = 0;
} history;
static struct {
    lv_obj_t *link, *brightness, *quiet, *endpoints[2];
} settings;
lv_obj_t *drawer = nullptr;
bool quiet = false;
int unread = 0;
/* The threads as they were, to see which finished. */
EXT_RAM_BSS_ATTR static deck_t3_lane_t known_lanes[DECK_T3_MAX];
static int known_count = 0;
static uint32_t lanes_seen = 0;
/* What a button does; the notifications' rows come last, OpenEvent + row. */
enum DrawerAction { Close, Dimmer, Brighter, GameMode, NextOutput, NextMicrophone, Reconnect, Newer, Older, OpenEvent };

/* ---- The history ---- */
static void show_history() {
    const int pages = LV_MAX(1, (history.count + Rows - 1) / Rows);
    history.page = LV_MIN(history.page, pages - 1);
    char page[24];
    snprintf(page, sizeof(page), "%d / %d", history.page + 1, pages);
    set_text(history.position, page);
    lv_obj_set_hidden(history.empty, history.count != 0);
    for (int r = 0; r < Rows; ++r) {
        const int index = history.page * Rows + r;
        auto *row = history.rows[r];
        lv_obj_set_hidden(row, index >= history.count);
        if (index >= history.count) continue;
        const auto &item = events[index];
        set_text(lv_obj_get_child(row, 0), item.at);
        set_text(lv_obj_get_child(row, 1), item.text);
        set_text(lv_obj_get_child(row, 2), item.thread[0] ? "T3  >" : "");
        lv_obj_set_clickable(row, item.thread[0]);
    }
}
void record_event(const char *text, const char *thread) {
    memmove(events + 1, events, sizeof(events[0]) * (DECK_NOTICE_HISTORY - 1));
    auto &item = events[0];
    snprintf(item.text, sizeof(item.text), "%s", text);
    snprintf(item.thread, sizeof(item.thread), "%s", thread);
    snprintf(item.at, sizeof(item.at), "%s%s", time_service_time_text(), time_service_meridiem());
    history.count = LV_MIN(history.count + 1, DECK_NOTICE_HISTORY);
    if (drawer_open()) {
        history.page = 0;
        show_history();
        return;
    }
    unread = LV_MIN(unread + 1, DECK_NOTICE_HISTORY);
    history.unread_t3 = 0;
    for (int i = 0; i < unread; ++i) history.unread_t3 += events[i].thread[0] != 0;
    show_unread(unread, history.unread_t3);
}
/* A thread that finished or failed since the last look is an event. */
static void track_threads() {
    if (lanes_seen == deck_model_t3_version()) return;
    lanes_seen = deck_model_t3_version();
    EXT_RAM_BSS_ATTR static deck_t3_lane_t lanes[DECK_T3_MAX];
    const int count = deck_model_t3(lanes, DECK_T3_MAX);
    for (int i = 0; i < count; ++i) {
        const auto &lane = lanes[i];
        reopen_t3(lane);
        if (lane.state != DECK_T3_DONE && lane.state != DECK_T3_FAILED) continue;
        for (int j = 0; j < known_count; ++j) {
            const auto &old = known_lanes[j];
            if (strcmp(old.id, lane.id) || (old.state != DECK_T3_WORKING && old.state != DECK_T3_WAITING)) continue;
            char title[160];
            snprintf(title, sizeof(title), "%s   %s", lane.state == DECK_T3_DONE ? "Completed" : "Failed", lane.name);
            record_event(title, lane.id);
            break;
        }
    }
    if (count && !t3_open_id()[0]) cancel_resume();
    memcpy(known_lanes, lanes, sizeof(lanes[0]) * count);
    known_count = count;
}

/* ---- Opening, following and closing ---- */
static void fill_settings() {
    char value[140];
    snprintf(value, sizeof(value), "Brightness    %d%%", deck_model_brightness());
    set_text(settings.brightness, value);
    const bool linked = host_linked();
    set_text(settings.link, linked ? "PC connected" : "PC offline");
    set_text_color(settings.link, linked ? Accent : Amber);
    set_text(settings.quiet, quiet ? "Game mode   \xC2\xB7   Banners off" : "Game mode   \xC2\xB7   Off");
    set_text_color(settings.quiet, quiet ? Accent : Text);
    for (int i = 0; i < 2; ++i) {
        deck_model_endpoint(i, value, sizeof(value));
        set_text(settings.endpoints[i], !linked ? "PC offline" : value[0] ? value : "Waiting for PC");
    }
}
void sync_drawer() {
    history.page = 0;
    show_history();
    fill_settings();
}
void drawer_signature(Hash &hash) {
    hash.add(deck_model_brightness());
    hash.add(quiet);
    hash.add(history.count);
    if (history.count) {
        hash.text(events[0].text);
        hash.text(events[0].at);
    }
    char name[140];
    for (bool mic : {false, true}) {
        deck_model_endpoint(mic, name, sizeof(name));
        hash.text(name);
    }
}
void close_drawer() {
    if (!drawer_open()) return;
    const bool fresh = keys_picture_fresh();
    pictures_hold();
    lv_obj_set_hidden(drawer, true);
    lv_obj_set_hidden(views[view], false);
    keep_keys_picture(fresh);
    update_tile_cuts();
    pictures_open();
    show_keys_picture();
}
static void refresh_drawer() {
    if (!drawer_open()) return;
    if (deck_model_locked() || deck_model_dimmed() || lv_screen_active() != screen)
        close_drawer();
    else
        fill_settings();
}
void update_drawer() {
    track_threads();
    refresh_drawer();
}
static void open_drawer() {
    if (deck_model_locked() || booting() || about_open() || key_page_moving() || deck_model_dimmed() ||
        lv_screen_active() != screen)
        return;
    confirm_stop();
    wait_release_all();
    close_notice();
    pictures_hold();
    lv_obj_set_hidden(drawer, false);
    lv_obj_set_hidden(views[view], true);
    lv_obj_update_layout(drawer);
    update_tile_cuts();
    history.page = unread = history.unread_t3 = 0;
    show_history();
    show_unread(0, 0);
    if (host_linked()) send(R"({"type":"quick","do":"read"})");
    refresh_drawer();
    pictures_open();
}
void drawer_gesture(lv_event_t *event) {
    auto *indev = static_cast<lv_indev_t *>(lv_event_get_target(event));
    if (touch_start.y <= HeadH && lv_indev_get_gesture_dir(indev) == LV_DIR_BOTTOM && !drawer_open()) open_drawer();
}

/* ---- Buttons ---- */
static void open_event(int row) {
    const int i = history.page * Rows + row;
    if (i >= history.count || !events[i].thread[0]) return;
    close_drawer();
    close_t3();
    set_view(ViewT3);
    for (int j = 0; j < known_count; ++j)
        if (!strcmp(known_lanes[j].id, events[i].thread)) {
            open_t3(known_lanes[j]);
            break;
        }
}
static void change_brightness(int by) {
    deck_model_request_brightness(LV_CLAMP(1, deck_model_brightness() + by, 100), true);
}
static void turn_history(int step) {
    history.page = LV_MAX(0, history.page + step);
    show_history();
}
static void action_pressed(lv_event_t *event) {
    if (deck_model_locked()) return;
    const int action = slot_of(event);
    switch (action) {
        case Close: close_drawer(); break;
        case Dimmer: change_brightness(-10); break;
        case Brighter: change_brightness(10); break;
        case GameMode: quiet = !quiet; break;
        case NextOutput:
            if (host_linked()) send(R"({"type":"quick","do":"output"})");
            break;
        case NextMicrophone:
            if (host_linked()) send(R"({"type":"quick","do":"input"})");
            break;
        case Reconnect: send(R"({"type":"quick","do":"reconnect"})"); break;
        case Newer: turn_history(-1); break;
        case Older: turn_history(1); break;
        default: open_event(action - OpenEvent);
    }
}
static lv_obj_t *action_box(int x, int y, int w, int h, int action) {
    auto *item = box(drawer, x, y, w, h, 16, RailOn);
    lv_obj_set_clickable(item, true);
    pressed_bg(item, PressedBg);
    on(item, {LV_EVENT_CLICKED}, action_pressed, action);
    return item;
}
static lv_obj_t *action_button(const char *name, int x, int y, int w, int h,
                               DrawerAction action) { /* returns its words */
    return centered(
        label(action_box(x, y, w, h, action), name, 12, (h - 30) / 2, w - 24, &fq_font_dejavu_bold_24, Text));
}
static lv_obj_t *endpoint_card(const char *name, int x, int w,
                               DrawerAction action) { /* returns the words for the device in use */
    auto *card = action_box(x, 220, w, 112, action);
    label(card, name, 22, 14, 400, &fq_font_dejavu_20, Muted);
    auto *device = label(card, "", 22, 53, 470, &fq_font_dejavu_bold_24, Text);
    label(card, "Next", 500, 53, 84, &fq_font_dejavu_24, Accent);
    return device;
}
void build_drawer() {
    drawer = box(screen, 0, 0, W, H, 0, Bg);
    lv_obj_set_clickable(drawer, true);
    lv_obj_set_hidden(drawer, true);
    label(drawer, "Quick settings", 36, 29, 420, &fq_font_dejavu_bold_40, Text);
    settings.link = label(drawer, "", 604, 42, 250, &fq_font_dejavu_24, Accent);
    action_button("Reconnect", 854, 20, 211, 66, Reconnect);
    action_button("Close", 1081, 20, 163, 66, Close);
    box(drawer, 36, 110, 590, 94, 18, Card);
    settings.brightness = label(drawer, "", 60, 140, 348, &fq_font_dejavu_bold_24, Text);
    action_button("-", 418, 121, 88, 72, Dimmer);
    action_button("+", 520, 121, 88, 72, Brighter);
    settings.quiet = action_button("", 644, 110, 600, 94, GameMode);
    settings.endpoints[0] = endpoint_card("Audio output", 36, 590, NextOutput);
    settings.endpoints[1] = endpoint_card("Microphone", 644, 600, NextMicrophone);
    label(drawer, "Notifications", 36, 372, 560, &fq_font_dejavu_bold_28, Text);
    action_button("<", 958, 352, 86, 64, Newer);
    history.position = label(drawer, "", 1070, 370, 88, &fq_font_dejavu_24, Soft);
    action_button(">", 1158, 352, 86, 64, Older);
    history.empty = label(drawer, "No notifications yet", 36, 458, 900, &fq_font_dejavu_24, Muted);
    for (int r = 0; r < Rows; ++r) {
        auto *row = history.rows[r] = action_box(36, 432 + r * 72, 1208, 64, OpenEvent + r);
        label(row, "", 18, 19, 113, &fq_font_dejavu_20, Muted);
        label(row, "", 138, 17, 936, &fq_font_dejavu_24, Text);
        label(row, "", 1100, 17, 96, &fq_font_dejavu_24, Accent);
    }
    bsp_display_cull_children(drawer);
}
} // namespace ui
