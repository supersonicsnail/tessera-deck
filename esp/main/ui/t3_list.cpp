/* T3 Code's threads (host/t3_link.py): one lane each, those waiting for you first. A tap opens the thread
 * (t3_thread.cpp); Settle and Snooze at a row's right end put it away; settled threads can be browsed and restored. The
 * panel sends {"type":"t3","do":...,"id":...}; the host does the rest. */
#include "fast_draw.h"
#include "lvgl_private.h"
#include "screens.h"
#include <cstdio>

namespace ui {
constexpr int LaneH = 99, LaneGap = 13,
              LanePitch = LaneH + LaneGap; /* six lanes and the line of buttons fill the screen */
constexpr int BottomY = H - BodyY - 63;    /* that line, inside the list */
constexpr int ActionW = 90;
enum { ItemName, ItemLine, ItemWord, ItemAt, ItemSettle, ItemSnooze, ItemCount };
/* A lane: what it drew (a tap opens that thread, not whichever sits there now), its widget and its labels. */
struct Lane {
    deck_t3_lane_t shown{};
    lv_obj_t *row = nullptr;
    FastLabel labels[ItemCount]{};
    FittedText texts[ItemCount]{}; /* cut to one line with an ellipsis where they are wider than the label */
};
static Lane lanes[DECK_T3_MAX];
static struct {
    lv_obj_t *root, *area, *summary;
    int count = -1;
    uint32_t version = 0, dot_version = 0;
    bool dirty = false;   /* a hidden list is rebuilt when shown */
    bool history = false; /* the settled threads show */
    char problem[96] = "";
    bool auth = false;
} list;
static struct {
    lv_obj_t *card = nullptr;
    int lane = -1;
} snooze;

uint32_t t3_color(uint8_t state) {
    switch (state) {
        case DECK_T3_WAITING: return Amber;
        case DECK_T3_WORKING: return Cyan;
        case DECK_T3_DONE: return Accent;
        case DECK_T3_FAILED: return Red;
        default: return Muted;
    }
}
const char *t3_word(uint8_t state) {
    static const char *const Words[] = {"Idle", "Working", "Waiting for you", "Done", "Failed", "Stopped"};
    return Words[state <= DECK_T3_STOPPED ? state : 0];
}
/* The lane's second line: the project, then what the thread is doing (or its state when the host sent no words). */
using LaneLine = char[sizeof(deck_t3_lane_t::project) + sizeof(deck_t3_lane_t::text) + 8];
static void lane_line(const deck_t3_lane_t &lane, LaneLine &out) {
    const char *words = lane.text[0]                    ? lane.text
                        : lane.state == DECK_T3_WORKING ? "Working"
                        : lane.state == DECK_T3_WAITING ? "Has a question for you"
                                                        : "";
    snprintf(out, sizeof(out), "%s%s%s", lane.project, lane.project[0] && words[0] ? "  \xC2\xB7  " : "", words);
}
void mark_t3_list_old() { list.dirty = true; }
bool t3_list_old() { return list.dirty || list.version != deck_model_t3_version(); }
int t3_list_rows() { return list.count; }
void show_t3_list(bool shown) { lv_obj_set_hidden(list.root, !shown); }
void t3_list_signature(Hash &hash) {
    hash.add(deck_model_t3_version());
    hash.add(list.history);
    hash.add(list.dirty);
}

/* ---- Rows drawn directly ---- */
#if UI_FAST_ROWS
/* Layout changes only on the UI thread, between frames. Both draw workers can read it. */
EXT_RAM_BSS_ATTR static bsp_text_row_t row_layout[DECK_T3_MAX];
static bool waits(int i) { return lanes[i].shown.state == DECK_T3_WAITING; }
static lv_obj_t *fast_row(int i) {
    auto &lane = lanes[i];
    auto &row = row_layout[i];
    if (!lane.row) return nullptr;
    for (int j = 0; j < ItemCount; ++j)
        if (!lane.labels[j].draw || !lane.labels[j].obj || row.labels[j].count < 0) return nullptr;
    /* Layout is stable for the whole refresh, including all tiles of this row. LVGL draws a bordered card's fill a
     * pixel smaller, under the border. */
    lv_area_t card = lane.row->coords;
    if (waits(i)) lv_area_increase(&card, -1, -1);
    if (!lv_area_is_equal(&row.card, &card)) {
        row.card = card;
        row.dot = lv_obj_get_child(lane.row, 0)->coords;
        for (int j = 0; j < ItemCount; ++j) row.labels[j].box = lane.labels[j].obj->coords;
    }
    return lane.row;
}
static void draw_list(lv_event_t *event) {
    static bool skipped = false;
    if (fast_rows_skipped(event, list.area, skipped) || list.count <= 0 || list.history || list.dirty || snooze.card)
        return;
    draw_fast_rows(event,
                   {list.area, list.count, LanePitch, list.area->coords.y1 + BottomY, row_layout, fast_row,
                    [](int i) { return waits(i) ? lanes[i].row : nullptr; }},
                   skipped);
}
static void prepare_layout(int i, uint32_t color) {
    auto &row = row_layout[i];
    row.card = {};
    row.card_color = lv_color_hex(Card);
    row.dot_color = lv_color_hex(color);
    row.radius = 23 - waits(i);
    row.dot_radius = 9;
}
static void prepare_run(int i, int item, int32_t w, int32_t h) {
    const auto &from = lanes[i].labels[item];
    lv_draw_label_dsc_t dsc;
    lv_draw_label_dsc_init(&dsc);
    dsc.align = from.align;
    dsc.color = from.color;
    dsc.font = from.font;
    dsc.text = lanes[i].texts[item];
    bsp_prepare_label_run(&row_layout[i].labels[item], &dsc, w, h);
}
#else
static void prepare_layout(int, uint32_t) {}
static void prepare_run(int, int, int32_t, int32_t) {}
#endif
/* Reads a label's look after it was made or changed. */
static void sync_label(int i, int item) {
    auto &fast = lanes[i].labels[item];
    auto &text = lanes[i].texts[item];
    fast.draw = fast.hid = false;
    if (!fast.obj) return;
    fast.font = lv_obj_get_style_text_font(fast.obj, LV_PART_MAIN);
    fast.color = lv_obj_get_style_text_color(fast.obj, LV_PART_MAIN);
    fast.align = lv_obj_get_style_text_align(fast.obj, LV_PART_MAIN);
    const char *words = lv_label_get_text(fast.obj);
    if (!words[0]) return;
    const int32_t w = lv_obj_get_style_width(fast.obj, LV_PART_MAIN),
                  h = lv_obj_get_style_height(fast.obj, LV_PART_MAIN);
    fast.draw = fit_text(words, w, fast.font, text, sizeof(text), "\xE2\x80\xA6");
    if (fast.draw) prepare_run(i, item, w, h);
}
static void draw_lane(lv_event_t *event) {
    auto *lane = static_cast<Lane *>(lv_event_get_user_data(event));
    draw_labels(event, lane->labels, lane->texts, ItemCount);
}

/* ---- Settle, Snooze and history ---- */
static void send_lane(const char *what, const char *id, const char *rest = "") {
    send("{\"type\":\"t3\",\"do\":\"%s\",\"id\":\"%s\"%s}", what, id, rest);
}
static void close_snooze() {
    if (snooze.card) lv_obj_delete(snooze.card);
    snooze.card = nullptr;
    snooze.lane = -1;
}
/* The row fades until the host's next list drops it (the host passes it to T3's t3_thread_organize); a host that
 * refuses brings it back with a notice. */
static void put_away(int i, const char *what, const char *rest = "") {
    send_lane(what, lanes[i].shown.id, rest);
    if (auto *row = lanes[i].row) {
        lv_obj_set_style_opa(row, LV_OPA_40, 0);
        lv_obj_set_clickable(row, false);
    }
}
/* Snooze first asks how long, in a small card over the list. */
constexpr struct {
    const char *key, *words;
} SnoozeChoices[] = {{"1h", "1 hour"}, {"3h", "3 hours"}, {"morning", "Tomorrow, 9:00"}, {nullptr, "Cancel"}};
static void snooze_pressed(lv_event_t *event) {
    const char *key = SnoozeChoices[slot_of(event)].key;
    const int i = snooze.lane;
    close_snooze();
    if (!key || i < 0 || i >= list.count || !can_send()) return;
    char rest[24];
    snprintf(rest, sizeof(rest), ",\"for\":\"%s\"", key);
    put_away(i, "snooze", rest);
}
static void open_snooze(int i) {
    close_snooze();
    snooze.lane = i;
    constexpr int CardW = 413, ButtonH = 73, Pitch = ButtonH + 13, CardH = 70 + 4 * Pitch + 10;
    const int y = LV_CLAMP(0, i * LanePitch + LaneH / 2 - CardH / 2, lv_obj_get_height(list.area) - CardH);
    auto *card = snooze.card = box(list.area, ContentW - CardW - 15, y, CardW, CardH, 23, RailBg);
    border(card, 2, Line);
    lv_obj_set_clickable(card, true); /* a tap on the card's edge is not a tap on the row under it */
    label(card, "Snooze until", 23, 20, CardW - 45, &fq_font_dejavu_bold_24, Muted);
    for (int n = 0; n < 4; ++n) {
        const bool choice = SnoozeChoices[n].key;
        auto *item =
            button(card, 18, 70 + n * Pitch, CardW - 35, ButtonH, 18, choice ? Card : RailBg, snooze_pressed, n);
        border(item, choice ? 2 : 0, Line);
        pressed_bg(item, RailOn);
        caption(item, SnoozeChoices[n].words, CardW - 35, &fq_font_dejavu_bold_24, choice ? Text : Muted);
    }
}
/* Action 0 is Settle, 1 Snooze */
static int action_x(int action) {
    return ContentW - 20 - (2 - action) * ActionW - (1 - action) * 15;
}
/* Settle and Snooze are icons drawn with the row, not buttons of their own: told apart by where the finger lifted, and
 * a little wider than they look. */
static void lane_pressed(lv_event_t *event) {
    const int i = slot_of(event);
    if (i < 0 || i >= list.count || deck_model_locked()) return;
    lv_area_t row;
    lv_obj_get_coords(lanes[i].row, &row);
    const int x = touch_point().x - row.x1;
    for (int action = 0; action < 2; ++action) {
        if (x < action_x(action) - 8 || x >= action_x(action) + ActionW + 8) continue;
        if (!host_linked()) return;
        if (action == 0) {
            close_snooze();
            put_away(i, "settle");
        } else if (snooze.lane == i)
            close_snooze();
        else
            open_snooze(i);
        return;
    }
    close_snooze();
    open_t3(lanes[i].shown);
}
/* Buttons under the list; numbers below DECK_T3_MAX restore that row's thread. */
enum { OpenHistory = DECK_T3_MAX, CloseHistory, NewerHistory, OlderHistory };
static void list_button(const char *title, int x, int y, int width, int action) {
    auto *item = button(
        list.area, x, y, width, 60, 15, RailOn,
        [](lv_event_t *event) {
            const int action = slot_of(event);
            if (deck_model_locked()) return;
            if (action < OpenHistory) {
                if (action < list.count) send_lane("restore", lanes[action].shown.id);
                return;
            }
            if (action == OpenHistory || action == CloseHistory) {
                list.history = action == OpenHistory;
                list.dirty = true;
            }
            if (action != CloseHistory)
                send_lane(action == OpenHistory ? "settled" : action == NewerHistory ? "newer" : "older", "");
        },
        action);
    caption(item, title, width, &fq_font_dejavu_bold_24, Text);
}

/* ---- Building ---- */
static void clear_list() {
    close_snooze();
    lv_obj_clean(list.area);
    for (auto &lane : lanes) {
        lane.row = nullptr;
        for (auto &item : lane.labels) item = FastLabel{};
    }
}
static void build_history() {
    constexpr int ButtonW = 200, TextW = ContentW - ButtonW - 15;
    clear_list();
    deck_t3_lane_t settled[DECK_T3_MAX]{};
    bool prev = false, more = false;
    list.count = deck_model_t3_history(settled, &prev, &more);
    for (int i = 0; i < list.count; ++i) {
        const auto &lane = lanes[i].shown = settled[i];
        const int y = i * LanePitch;
        label(list.area, lane.name, 0, y, TextW, &fq_font_dejavu_bold_30, Text);
        label(list.area, lane.project, 0, y + 36, TextW, &fq_font_dejavu_24, Muted);
        list_button("Restore", ContentW - ButtonW, y, ButtonW, i);
    }
    list_button("Back", 0, BottomY, ButtonW, CloseHistory);
    if (prev) list_button("Newer", ContentW - 2 * ButtonW - 13, BottomY, ButtonW, NewerHistory);
    if (more) list_button("Older", ContentW - ButtonW, BottomY, ButtonW, OlderHistory);
    set_text(list.summary, list.count ? "Settled threads" : "No settled threads");
    set_text_color(list.summary, Muted);
}
static void build_lane(int i, const deck_t3_lane_t &lane) {
    constexpr int RightW = 238, TextX = 60, ActionsW = 2 * ActionW + 15 + 20;
    constexpr int RightX = ContentW - RightW - ActionsW - 25, TextW = RightX - TextX;
    const lv_font_t *name_font = &fq_font_dejavu_bold_30, *line_font = &fq_font_dejavu_24;
    const int name_h = lv_font_get_line_height(name_font), line_h = lv_font_get_line_height(line_font);
    const int top = (LaneH - name_h - 8 - line_h) / 2, line_y = top + name_h + 8;
    const uint32_t color = t3_color(lane.state);
    auto &to = lanes[i];
    to.shown = lane;
    auto *row = to.row = button(list.area, 0, i * LanePitch, ContentW, LaneH, 23, Card, lane_pressed, i);
    bsp_display_cull_children(row);
    pressed_bg(row, RailOn);
    if (lane.state == DECK_T3_WAITING) border(row, 2, Amber);
    box(row, 25, top + name_h / 2 - 9, 18, 18, 9, color); /* the state's dot, on the name's line */
    const bool quiet_thread = lane.state == DECK_T3_IDLE || lane.state == DECK_T3_STOPPED;
    auto *name = to.labels[ItemName].obj =
        label(row, lane.name, TextX, top, TextW, name_font, quiet_thread ? Soft : Text);
    LaneLine line;
    lane_line(lane, line);
    to.labels[ItemLine].obj = label(row, line, TextX, line_y, TextW, line_font, Muted);
    auto *word = to.labels[ItemWord].obj =
        right_aligned(label(row, t3_word(lane.state), RightX, top, RightW, &fq_font_dejavu_bold_24, color));
    align_baseline(word, name);
    to.labels[ItemAt].obj = right_aligned(label(row, lane.at, RightX, line_y, RightW, line_font, Dim));
    to.labels[ItemSettle].obj = glyph(row, "lc:e06c", action_x(0) + ActionW / 2, LaneH / 2, 38, Soft);
    to.labels[ItemSnooze].obj = glyph(row, "lc:e087", action_x(1) + ActionW / 2, LaneH / 2, 38, Soft);
    prepare_layout(i, color);
    for (int item = 0; item < ItemCount; ++item) sync_label(i, item);
    for (auto code : {LV_EVENT_DRAW_MAIN, LV_EVENT_DRAW_POST_END}) lv_obj_add_event_cb(row, draw_lane, code, &to);
}
static void build_empty() {
    const bool trouble = list.problem[0];
    glyph(list.area, ViewIcons[ViewT3], ContentW / 2, 188, 90, trouble ? Amber : Line);
    const char *title = list.auth ? "Sign in to T3 Code" : trouble ? "T3 Code is not answering" : "No active threads";
    const char *hint = list.auth ? "Approve Tessera in T3 Code from the Tessera app on the PC"
                       : trouble ? list.problem
                                 : "Threads that work, wait for you or finished in the last few hours show here";
    centered(label(list.area, title, 0, 263, ContentW, &fq_font_dejavu_bold_30, trouble ? Amber : Muted));
    centered(label(list.area, hint, 0, 315, ContentW, &fq_font_dejavu_24, Dim));
}
/* The same lanes with new words (a working thread's line changes every few seconds): only those labels change.
 * A rebuild would redraw the whole list each time and drop a tap in progress. */
static bool update_lanes(const deck_t3_lane_t *latest, int count, const char *problem, bool auth) {
    if (list.dirty || count != list.count || strcmp(problem, list.problem) || auth != list.auth) return false;
    for (int i = 0; i < count; ++i)
        if (strcmp(lanes[i].shown.id, latest[i].id) || lanes[i].shown.state != latest[i].state) return false;
    for (int i = 0; i < count; ++i) {
        auto &old = lanes[i].shown;
        auto change = [i](int item, const char *text) {
            set_text(lanes[i].labels[item].obj, text);
            sync_label(i, item);
        };
        if (strcmp(old.name, latest[i].name)) change(ItemName, latest[i].name);
        if (strcmp(old.project, latest[i].project) || strcmp(old.text, latest[i].text)) {
            LaneLine line;
            lane_line(latest[i], line);
            change(ItemLine, line);
        }
        if (strcmp(old.at, latest[i].at)) change(ItemAt, latest[i].at);
        old = latest[i];
    }
    return true;
}
void sync_t3_list() {
    const uint32_t version = deck_model_t3_version(); /* before the copy: a change during it is drawn next tick */
    if (list.history) {
        list.version = version;
        build_history();
        list.dirty = false;
        return;
    }
    deck_t3_lane_t latest[DECK_T3_MAX];
    const int count = deck_model_t3(latest, DECK_T3_MAX);
    char problem[sizeof(list.problem)];
    bool auth = false;
    deck_model_t3_problem(problem, sizeof(problem), &auth);
    int waiting = 0;
    for (int i = 0; i < count; ++i) waiting += latest[i].state == DECK_T3_WAITING;
    const bool rebuild = !update_lanes(latest, count, problem, auth);
    if (rebuild) {
        marks_off(list.area); /* marked once, as a page of keys */
        clear_list();
        list.count = count;
        snprintf(list.problem, sizeof(list.problem), "%s", problem);
        list.auth = auth;
        for (int i = 0; i < count; ++i) build_lane(i, latest[i]);
        list_button("Settled threads", 0, BottomY, 275, OpenHistory);
        if (!count) build_empty();
    }
    char summary[48];
    if (problem[0])
        snprintf(summary, sizeof(summary), "%s", auth ? "Sign-in needed" : "T3 Code not answering");
    else if (waiting > 1)
        snprintf(summary, sizeof(summary), "%d need you", waiting);
    else
        snprintf(summary, sizeof(summary), "%s", waiting ? "One needs you" : count ? "Nobody is waiting" : "");
    set_text(list.summary, summary);
    set_text_color(list.summary, waiting || problem[0] ? Amber : Muted);
    if (rebuild) {
        lv_obj_update_layout(list.root);
        marks_on(list.root);
        draw_in_strips(list.root);
    }
    list.version = list.dot_version = version;
    list.dirty = false;
    update_rail_dot();
}
/* The list is rebuilt only while it shows: behind an open thread or another screen only the rail dot follows. The open
 * thread follows only while it shows, so a new message is never drawn behind the mixer or the clock. */
void update_t3() {
    const bool seen = view == ViewT3 && deck_model_screen() == DECK_SCREEN_DECK;
    if (t3_list_old()) {
        if (seen && !t3_open_id()[0])
            sync_t3_list();
        else if (list.dot_version != deck_model_t3_version()) {
            list.dot_version = deck_model_t3_version();
            update_rail_dot();
        }
    }
    if (seen) sync_t3_thread();
}
void build_t3_list() {
    list.root = clear_box(views[ViewT3], 0, 0, W - Rail, H);
    take_gestures(list.root, back_to_keys);
    head(list.root, "T3 Code", &list.summary);
    list.area = cards[ViewT3] = clear_box(list.root, Pad, BodyY, ContentW, H - BodyY);
    add_offline_card(list.area, list.summary);
#if UI_FAST_ROWS
    add_fast_rows(list.root, draw_list);
#endif
    for (auto *parent : {list.root, list.area}) bsp_display_cull_children(parent);
}
} // namespace ui
