/* The rail: one button for each entry the host chose (screens and shortcuts), at most seven; and which screen shows. */
#include "screens.h"
#include <cstdio>

namespace ui {
constexpr int RailTop = 105, RailPitch = 95;
/* deck_rail_item_t's kinds, and the screen each shows; None for a shortcut. */
constexpr uint8_t PageShortcut = 4, StepsShortcut = 5;
constexpr int None = -1;
static int view_of(uint8_t kind) {
    static constexpr int8_t Views[] = {ViewKeys, ViewT3,   ViewMixer, ViewStatus,  None,
                                       None,     ViewTodo, None,      ViewDiscord, ViewSpotify, ViewCouch};
    return kind < sizeof(Views) ? Views[kind] : None;
}
const char *const ViewIcons[ViewCount] = {"lc:e0ff", "lc:e1bb", "lc:e162", "lc:e038", "lc:e4c3", "lc:e118", "lc:e122", "lc:e2c4"};
const char *const ViewNames[ViewCount] = {"keys", "t3", "mixer", "status", "todo", "discord", "spotify", "couch"};
static const char *const Captions[ViewCount] = {"Keys", "T3", "Mixer", "PC", "To-do", "Discord", "Spotify", "Couch"};

lv_obj_t *screen = nullptr, *views[ViewCount]{}, *cards[ViewCount]{};
int view = ViewKeys;
lv_subject_t *link_subject = nullptr, *lock_subject = nullptr;
struct RailButton {
    deck_rail_item_t item{};
    lv_obj_t *button = nullptr, *icon = nullptr, *caption = nullptr;
};
static RailButton buttons[DECK_RAIL_MAX];
static struct {
    lv_obj_t *items, *marker = nullptr, *dot = nullptr, *t3_count = nullptr, *clock_count;
    int count = 0, pitch = 0, button_h = 0, unread = 0, unread_t3 = 0;
    uint32_t version = 0;
} bar;

/* ---- Counts ---- */
/* A red pill with a number, hidden at 0. */
static lv_obj_t *counter(lv_obj_t *parent, int x, int y) {
    auto *shown = box(parent, x, y, 36, 26, 13, Red);
    lv_obj_set_hidden(shown, true);
    centered(label(shown, "", 0, 1, 36, &fq_font_dejavu_bold_20, Bg));
    return shown;
}
static void show_count(lv_obj_t *counter, int count) {
    if (!counter) return;
    lv_obj_set_hidden(counter, !count);
    if (!count) return;
    char text[12];
    snprintf(text, sizeof(text), "%d", count);
    set_text(lv_obj_get_child(counter, 0), text);
}
/* The dot on the T3 button: a thread waits for you. The panel never jumps to it by itself. */
void update_rail_dot() {
    if (!bar.dot) return;
    deck_t3_lane_t lanes[DECK_T3_MAX];
    bool waiting = false;
    const int count = deck_model_t3(lanes, DECK_T3_MAX);
    for (int i = 0; i < count; ++i) waiting = waiting || lanes[i].state == DECK_T3_WAITING;
    lv_obj_set_hidden(bar.dot, bar.unread_t3 || !waiting || view == ViewT3);
}
void show_unread(int all, int t3) {
    bar.unread = all;
    bar.unread_t3 = t3;
    show_count(bar.clock_count, all);
    show_count(bar.t3_count, t3);
    update_rail_dot();
}

/* ---- Buttons ---- */
/* Set only when it differs, as set_color: a view change drew the whole rail again for the two buttons that change. */
static void set_bg_opa(lv_obj_t *object, lv_opa_t opa) {
    lv_style_value_t now;
    if (lv_obj_get_local_style_prop(object, LV_STYLE_BG_OPA, &now, 0) == LV_STYLE_RES_FOUND && now.num == opa) return;
    lv_obj_set_style_bg_opa(object, opa, 0);
}
/* The button that is lit: the shortcut to the page that shows, else the screen's own. */
static int active_button() {
    const auto context = deck_model_context();
    if (view == ViewKeys)
        for (int i = 0; i < bar.count; ++i) {
            const auto &item = buttons[i].item;
            if (item.kind == PageShortcut && !strcmp(item.profile, context.profile) && !strcmp(item.page, context.page))
                return i;
        }
    for (int i = 0; i < bar.count; ++i)
        if (view_of(buttons[i].item.kind) == view) return i;
    return None;
}
void refresh_rail() {
    const int active = active_button();
    for (int i = 0; i < bar.count; ++i) {
        const auto &shown = buttons[i];
        set_bg_opa(shown.button, i == active ? LV_OPA_COVER : LV_OPA_TRANSP);
        set_text_color(shown.icon, i == active ? Text : Dim);
        if (shown.caption) set_text_color(shown.caption, i == active ? Soft : Dim);
    }
    if (bar.marker) {
        lv_obj_set_hidden(bar.marker, active == None);
        if (active != None) lv_obj_set_y(bar.marker, RailTop + active * bar.pitch + (bar.button_h - 45) / 2);
    }
    update_rail_dot();
}
/* A short light on a button that ran something, so the tap is seen. */
static void flash_button(lv_obj_t *button) {
    lv_obj_set_style_bg_opa(button, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(button, lv_color_hex(OkBg), 0);
    lv_timer_t *back = lv_timer_create(
        [](lv_timer_t *timer) {
            auto *target = static_cast<lv_obj_t *>(lv_timer_get_user_data(timer));
            if (lv_obj_is_valid(target)) {
                lv_obj_set_style_bg_color(target, lv_color_hex(RailOn), 0);
                refresh_rail();
            }
            lv_timer_delete(timer);
        },
        400, button);
    lv_timer_set_repeat_count(back, 1);
}
static void button_pressed(lv_event_t *event) {
    const int index = slot_of(event);
    if (index >= bar.count || deck_model_locked()) return;
    if (!t3_open_id()[0]) cancel_resume();
    const uint8_t kind = buttons[index].item.kind;
    const int opens = view_of(kind);
    if (opens == None && !host_linked()) return; /* nobody on the PC would act on it */
    /* Which screen shows: the host reads the mixer often only for its screen, and counts the tap as activity. */
    if (opens != None) send("{\"type\":\"view\",\"v\":%d}", opens);
    /* Keys while the keys already show: back to the page before a shortcut (or the first page). Without this the tap
     * changed nothing after a shortcut, and the keys button seemed dead. */
    if (opens == None || (opens == ViewKeys && view == ViewKeys)) send("{\"type\":\"rail\",\"i\":%d}", index);
    if (kind == StepsShortcut)
        flash_button(buttons[index].button); /* runs steps on the PC: the screen stays */
    else
        set_view(opens == None ? ViewKeys : opens);
}
static void build_button(int i) {
    constexpr int X = 10, Width = Rail - 2 * X;
    auto &to = buttons[i];
    const bool with_caption = bar.button_h >= 70;
    const int y = RailTop + i * bar.pitch, icon_y = with_caption ? bar.button_h / 2 - 11 : bar.button_h / 2,
              opens = view_of(to.item.kind);
    to.button = button(bar.items, X, y, Width, bar.button_h, 20, RailOn, button_pressed, i);
    to.icon = glyph(to.button, opens != None ? ViewIcons[opens] : to.item.icon, Width / 2, icon_y, 35, Dim);
    if (!to.icon) to.icon = glyph(to.button, ViewIcons[ViewKeys], Width / 2, icon_y, 35, Dim);
    if (!with_caption) return;
    char words[40];
    if (to.item.kind == PageShortcut)
        title_case(to.item.page, words, sizeof(words));
    else
        snprintf(words, sizeof(words), "%s", opens != None ? Captions[opens] : "Run");
    to.caption = centered(label(to.button, words, 3, icon_y + 25, Width - 5, &fq_font_dejavu_16, Dim));
}
void fill_rail() {
    deck_rail_item_t latest[DECK_RAIL_MAX]{};
    bar.version = deck_model_rail_version();
    int count = deck_model_rail(latest, DECK_RAIL_MAX);
    if (!count)
        for (; count <= ViewStatus; ++count)
            latest[count].kind = static_cast<uint8_t>(count); /* an older host: its four screens */
    bool has_keys = false;
    for (int i = 0; i < count; ++i) has_keys = has_keys || view_of(latest[i].kind) == ViewKeys;
    if (!has_keys && count < DECK_RAIL_MAX) {
        memmove(&latest[1], &latest[0], sizeof(latest[0]) * static_cast<size_t>(count));
        latest[0] = deck_rail_item_t{};
        ++count;
    }
    lv_obj_clean(bar.items);
    bar.dot = bar.t3_count = nullptr;
    bar.count = count;
    /* The buttons share the rail's height down to the clock, at most RailPitch apart; each has its name under the icon.
     * */
    bar.pitch = LV_MIN(RailPitch, (H - 122 - RailTop) / count);
    bar.button_h = bar.pitch - 10;
    bar.marker = box(bar.items, 0, RailTop + (bar.button_h - 45) / 2, 5, 45, 3, Accent);
    int t3 = None;
    for (int i = 0; i < count; ++i) {
        buttons[i] = RailButton{};
        buttons[i].item = latest[i];
        build_button(i);
        if (view_of(latest[i].kind) == ViewT3) t3 = i;
    }
    if (t3 != None) {
        const int y = RailTop + t3 * bar.pitch;
        bar.t3_count = counter(bar.items, Rail - 39, y + 2);
        bar.dot = box(bar.items, Rail - 10 - 25, y + 8, 16, 16, 9, Amber);
    }
    refresh_rail();
    show_unread(bar.unread, bar.unread_t3);
}
void update_rail() {
    if (bar.version == deck_model_rail_version()) return;
    fill_rail();
    for (int i = 0; i < bar.count; ++i)
        if (view_of(buttons[i].item.kind) == view) return;
    set_view(ViewKeys);
}
static void hide_when_linked(lv_obj_t *object, int32_t linked) { lv_obj_set_hidden(object, linked == 1); }
void build_rail(lv_obj_t *rail) {
    bar.items = clear_box(rail, 0, 0, Rail, H);
    auto *no_pc = centered(label(rail, "NO PC", 0, H - 116, Rail, &fq_font_dejavu_bold_20, Amber));
    lv_obj_bind_int(no_pc, link_subject, hide_when_linked);
    bar.clock_count = counter(rail, 8, H - 89);
    for (auto *parent : {rail, bar.items}) bsp_display_cull_children(parent);
}

/* ---- Which screen shows ---- */
void set_view(int next) {
    if (next < 0 || next >= ViewCount) return;
    confirm_stop();                       /* a hold on a confirm key does not outlive the screen it was made on */
    if (next != view) wait_release_all(); /* nor does any other touch: a hidden key would still get its click */
    pictures_hold();
    const int before = view;
    view = next;
    const bool fresh = keys_picture_fresh();
    /* Opened before its picture is made (just left, or just changed), a full screen is drawn in strips instead. */
    const bool in_strips = before != view && !drawer_open() && idle_running() && lv_screen_active() == screen &&
                           (view == ViewKeys ? !fresh : view_needs_strips());
    if (in_strips) marks_off(screen);
    for (int i = 0; i < ViewCount; ++i) lv_obj_set_hidden(views[i], i != view || drawer_open());
    keep_keys_picture(fresh);
    if (before != view) show_keys_picture();
    if (view == ViewT3 && !t3_open_id()[0] && t3_list_old()) sync_t3_list();
    if (view == ViewTodo && before != ViewTodo) open_todo();
    if (in_strips) {
        lv_obj_update_layout(views[view]);
        marks_on(screen);
    }
    refresh_rail();
    lv_obj_update_layout(views[view]);
    update_tile_cuts();
    if (before != view) pictures_open();
    if (in_strips) draw_in_strips(views[view]);
}
void back_to_keys(lv_event_t *) {
    if (take_swipe(LV_DIR_RIGHT) != LV_DIR_NONE) set_view(ViewKeys);
}

/* ---- With and without the PC ---- */
void add_offline_card(lv_obj_t *area, lv_obj_t *summary) {
    constexpr int CardW = 750;
    auto *card = box(lv_obj_get_parent(area), Pad + (ContentW - CardW) / 2, H / 2 - 100, CardW, 188, 28, WarnBg);
    border(card, 2, Amber);
    centered(label(card, "PC not connected", 0, 43, CardW, &fq_font_dejavu_bold_34, Amber));
    centered(label(card, "Start Tessera on the PC, or check the USB cable", 0, 108, CardW, &fq_font_dejavu_24, Soft));
    lv_obj_bind_int(card, link_subject, hide_when_linked);
    lv_obj_bind_int(area, link_subject, [](lv_obj_t *dimmed, int32_t linked) {
        lv_obj_set_style_opa(dimmed, linked == 1 ? LV_OPA_COVER : LV_OPA_40, 0);
    });
    if (summary)
        lv_obj_bind_int(summary, link_subject, [](lv_obj_t *words, int32_t linked) {
            if (linked == 0) {
                set_text(words, "PC not connected");
                set_text_color(words, Amber);
            }
        });
}
void update_link() {
    const int linked = host_linked() ? 1 : 0;
    if (linked == lv_subject_get_int(link_subject)) return;
    lv_subject_set_int(link_subject,
                       linked); /* the rail's NO PC, the About line, the offline cards and the dimming follow */
    if (!linked) return;
    mark_t3_list_old();
    sync_stats();
    request_t3_thread(); /* a host that starts again has forgotten which thread is open */
}
} // namespace ui
