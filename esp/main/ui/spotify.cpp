/* Spotify (host/spotify_service.py): tabs for playlists, albums, liked songs, what played last, search and devices; six
 * rows of the open list; and a bar with what plays. The PC reads Spotify and sends the rows; the panel sends taps back,
 * a row's with the number of the list it was on. */
#include "fast_draw.h"
#include "screens.h"
#include "icon_pack.h"
#include <cstdio>

namespace ui {
constexpr int Rows = DECK_SPOTIFY_ROWS, Tabs = DECK_SPOTIFY_TABS, SearchTab = 4;
constexpr int Gap = 10, TabH = 52, LineY = Top + TabH + Gap, LineH = 48, RowsY = LineY + LineH + Gap,
              RowPitch = (SpotifyBarY - RowsY) / Rows, RowH = RowPitch - Gap;
constexpr int KeysW = 430, PlayW = 92, RightW = 150,
              TextX = 25; /* a row's right end: its length, then its play button */
constexpr int BarH = 96, VolumeW = 200, VolumeX = ContentW - VolumeW - 113, ButtonW = 72;
constexpr uint32_t TabSettleMs = 1500, SendMs = 150;
enum MusicAction { Toggle, Previous, Next, Shuffle, Like, Back, PlayAll, PageUp, PageDown };
struct MusicRow {
    lv_obj_t *row, *title, *sub, *right, *play;
    uint32_t seen = 0;
};
static MusicRow rows[Rows];
EXT_RAM_BSS_ATTR static deck_spotify_list_t list, list_next;
EXT_RAM_BSS_ATTR static deck_spotify_now_t now;
static struct {
    lv_obj_t *all, *area, *keys, *tabs[Tabs], *heading, *back, *play_all, *up, *down, *pages, *note;
    int tab = 0, width = 0;
    uint32_t version = 0, tapped = 0;
    char query[DECK_SPOTIFY_QUERY] = "";
    ChangedRows changed;
} music;
static struct {
    lv_obj_t *song, *artist, *time, *done, *buttons[Like + 1], *icons[Like + 1], *level, *level_fill, *level_text;
    uint32_t version = 0, since = 0, volume_hold = 0, volume_sent = 0;
    int second = -1, volume = -1;
} bar;

static void say(const char *what, const char *rest = "") { send("{\"type\":\"spotify\",\"do\":\"%s\"%s}", what, rest); }
static void say(const char *what, int i) {
    char rest[16];
    snprintf(rest, sizeof(rest), ",\"i\":%d", i);
    say(what, rest);
}
static bool ready() { return can_send() && now.ok; }

/* ---- Rows ---- */
#if UI_FAST_ROWS
EXT_RAM_BSS_ATTR static bsp_text_row_t row_layout[Rows];
static bool fast[Rows]{};
static RowParts parts(int r) { return {rows[r].row, {rows[r].title, rows[r].sub, rows[r].right, rows[r].play}, 2}; }
static void prepare(int r) { fast[r] = prepare_row(row_layout[r], parts(r)); }
static void draw_rows(lv_event_t *event) {
    static bool skipped = false;
    if (fast_rows_skipped(event, music.area, skipped) || list.count <= 0) return;
    draw_fast_rows(event,
                   {music.area, list.count, RowPitch, SpotifyBarY, row_layout,
                    [](int r) { return fast[r] ? place_row(row_layout[r], parts(r)) : nullptr; },
                    [](int) { return static_cast<lv_obj_t *>(nullptr); }},
                   skipped);
}
#else
static void prepare(int) {}
#endif
/* The rows beside the search's letters are narrower. */
static void set_width(int width) {
    if (width == music.width) return;
    music.width = width;
    lv_obj_set_x(music.area, ContentW - width);
    lv_obj_set_width(music.area, width);
    for (auto &row : rows) {
        lv_obj_set_width(row.row, width);
        for (auto *shown : {row.title, row.sub}) lv_obj_set_width(shown, width - TextX - RightW - PlayW - 15);
        lv_obj_set_x(row.right, width - PlayW - RightW);
        lv_obj_set_x(row.play, width - PlayW / 2 - lv_obj_get_style_width(row.play, LV_PART_MAIN) / 2);
        row.seen = 0;
    }
    lv_obj_set_width(music.note, width);
}
static void fill_rows() {
    uint32_t changed = 0;
    marks_off(music.area);
    for (int r = 0; r < Rows; ++r) {
        const bool shown = r < list.count;
        const auto &from = list.rows[r];
        auto &to = rows[r];
        Hash hash;
        hash.add(shown ? 2 : 1);
        if (shown) {
            for (const char *words : {from.title, from.sub, from.right}) {
                hash.text(words);
                hash.add(0);
            }
            hash.add(from.play);
            hash.add(from.on);
        }
        if (hash.value == to.seen) continue;
        to.seen = hash.value;
        changed |= 1u << r;
        lv_obj_set_hidden(to.row, !shown);
        if (!shown) continue;
        set_text(to.title, from.title);
        set_text(to.sub, from.sub);
        set_text(to.right, from.right);
        set_text_color(to.title, from.on ? Accent : Text);
        lv_obj_set_hidden(to.play, !from.play);
        prepare(r);
    }
    music.changed.filled(music.area, changed);
}
void spotify_scan() { music.changed.scan(music.area); }

/* ---- The open list ---- */
static void show_tab() {
    for (int i = 0; i < Tabs; ++i) {
        set_bg(music.tabs[i], i == music.tab ? Accent : Card);
        set_text_color(lv_obj_get_child(music.tabs[i], 0), i == music.tab ? 0x06130C : Soft);
    }
}
static void show_query() {
    char text[DECK_SPOTIFY_QUERY + 8];
    snprintf(text, sizeof(text), "%.*s_", DECK_SPOTIFY_QUERY, music.query);
    set_text(music.heading, music.query[0] ? text : "What do you want to hear?");
    set_text_color(music.heading, music.query[0] ? Text : Muted);
}
/* What the rows' place says when there are none. */
static const char *list_note() {
    if (!music.version) return "Waiting for the PC";
    if (!now.ok) return now.note[0] ? now.note : "Sign in to Spotify in the Tessera app on the PC";
    if (list.count) return "";
    return list.busy ? "Asking Spotify\xE2\x80\xA6" : list.note;
}
static void show_list() {
    const bool search = music.tab == SearchTab && !list.open, letters_change = lv_obj_is_hidden(music.keys) == search;
    if (letters_change) marks_off(music.all);
    lv_obj_set_hidden(music.keys, !search);
    set_width(search ? ContentW - KeysW - 20 : ContentW);
    lv_obj_set_hidden(music.back, !list.open);
    lv_obj_set_hidden(music.play_all, !list.open);
    lv_obj_set_x(music.heading, list.open ? 125 : 0);
    if (search)
        show_query();
    else {
        set_text(music.heading, list.open ? list.head : "");
        set_text_color(music.heading, Text);
    }
    const bool paged = list.pages > 1;
    for (auto *shown : {music.up, music.down, music.pages}) lv_obj_set_hidden(shown, !paged);
    if (paged) {
        char text[24];
        snprintf(text, sizeof(text), "%d / %d", list.page, list.pages);
        set_text(music.pages, text);
        arrow_look(music.up, list.page > 1);
        arrow_look(music.down, list.page < list.pages);
    }
    const char *note = list_note();
    set_text(music.note, note);
    lv_obj_set_hidden(music.note, !note[0]);
    fill_rows();
    if (!letters_change) return;
    music.changed.rows = 0;
    lv_obj_update_layout(music.all);
    marks_on(music.all);
    draw_in_strips(music.all);
    update_tile_cuts();
}

/* ---- What plays ---- */
static void show_level(int level) {
    const bool known = level >= 0;
    lv_obj_set_hidden(bar.level, !known);
    lv_obj_set_hidden(bar.level_text, !known);
    if (!known) return;
    lv_obj_set_width(bar.level_fill, LV_MAX(28, VolumeW * level / 100));
    char text[16];
    snprintf(text, sizeof(text), "%d %%", level);
    set_text(bar.level_text, text);
}
static void show_time() {
    const int run = now.playing ? static_cast<int>((millis() - bar.since) / 1000) : 0;
    const int at = LV_MIN(now.position + run, now.length);
    if (at == bar.second) return;
    bar.second = at;
    char text[32] = "";
    if (now.length)
        snprintf(text, sizeof(text), "%d:%02d / %d:%02d", at / 60, at % 60, now.length / 60, now.length % 60);
    set_text(bar.time, text);
    lv_obj_set_width(bar.done,
                     now.length ? LV_MAX(1, static_cast<int>(static_cast<int64_t>(ContentW) * at / now.length)) : 0);
}
static void show_now() {
    set_text(bar.song, now.title[0] ? now.title : now.ok ? "Nothing is playing" : "Spotify");
    char who[160];
    if (now.artist[0] && now.device[0])
        snprintf(who, sizeof(who), "%s  \xC2\xB7  %s", now.artist, now.device);
    else
        snprintf(who, sizeof(who), "%s", now.artist[0] ? now.artist : now.device);
    const bool note = now.note[0] && now.ok; /* a note takes the time's place too */
    set_text(bar.artist, note ? now.note : who);
    set_text_color(bar.artist, note ? Amber : Muted);
    const int32_t words = lv_obj_get_style_width(bar.song, LV_PART_MAIN), width = note ? words : words - 175;
    if (lv_obj_get_style_width(bar.artist, LV_PART_MAIN) != width) lv_obj_set_width(bar.artist, width);
    lv_obj_set_hidden(bar.time, note);
    char packed[5]{};
    if (deck_lucide_glyph(now.playing ? "lc:e12e" : "lc:e13c", packed)) set_text(bar.icons[Toggle], packed);
    set_text_color(bar.icons[Shuffle], now.shuffle ? Accent : Soft);
    set_text_color(bar.icons[Like], now.liked == 1 ? Accent : Soft);
    lv_obj_set_hidden(bar.buttons[Like], now.liked < 0);
    if (!bar.volume_hold && bar.volume != now.volume) {
        bar.volume = now.volume;
        show_level(bar.volume);
    }
    bar.second = -1;
    show_time();
}
/* Follows the PC while the screen shows, or while its picture is made. */
void sync_spotify() {
    if (bar.volume_hold && due(bar.volume_hold)) {
        bar.volume_hold = 0;
        bar.version = 0;
    }
    bool list_changed = false;
    if (bar.version != deck_model_spotify_now_version()) {
        const bool was_ok = now.ok;
        bar.version = deck_model_spotify_now_version();
        deck_model_spotify_now(&now);
        bar.since = millis();
        show_now();
        list_changed = !was_ok || !now.ok;
    } else if (now.playing)
        show_time();
    if (music.version != deck_model_spotify_list_version()) {
        music.version = deck_model_spotify_list_version();
        deck_model_spotify_list(&list_next);
        const bool other_tab = list_next.tab != music.tab;
        /* A list sent before the tap on another tab arrived there must not pull the screen back. */
        if (other_tab && music.tapped && millis() - music.tapped < TabSettleMs) {
            music.version = 0;
            return;
        }
        list = list_next;
        music.tab = list.tab;
        if (other_tab) snprintf(music.query, sizeof(music.query), "%s", list.query);
        show_tab();
        list_changed = true;
    }
    if (list_changed) show_list();
}
/* Not what plays: its bar changes every second, and is drawn again just after the screen opens. */
void spotify_signature(Hash &hash) {
    hash.add(deck_model_spotify_list_version());
    hash.text(music.query);
    hash.add(music.tab);
}

/* ---- Touch ---- */
static void tab_pressed(lv_event_t *event) {
    const int tab = slot_of(event);
    if (!ready() || (tab == music.tab && !list.open)) return;
    music.tab = tab;
    music.tapped = millis();
    say("tab", tab);
    show_tab();
}
static void row_pressed(lv_event_t *event) {
    const int r = slot_of(event);
    if (!ready() || r >= list.count) return;
    lv_area_t area;
    lv_obj_get_coords(rows[r].row, &area);
    char rest[32];
    snprintf(rest, sizeof(rest), ",\"i\":%d,\"rev\":%d", r, list.rev);
    say(list.rows[r].play && touch_point().x > area.x2 - PlayW ? "play" : "row", rest);
}
static void turn(int step) {
    if (list.page + step < 1 || list.page + step > list.pages) {
        shake(music.area, step);
        return;
    }
    say("page", step);
}
static void action_pressed(lv_event_t *event) {
    static const char *const Words[] = {"toggle", "previous", "next", "shuffle", "like", "back", "all"};
    const int action = slot_of(event);
    if (!ready()) return;
    if (action == PageUp || action == PageDown) {
        turn(action == PageDown ? 1 : -1);
        return;
    }
    say(Words[action]);
    if (action != Toggle) return;
    now.position = LV_MAX(0, bar.second);
    bar.since = millis(); /* at once: Spotify's own answer takes a moment */
    now.playing = !now.playing;
    show_now();
}
static void letter_pressed(lv_event_t *event) {
    auto *keys = lv_event_get_target_obj(event);
    const uint32_t id = lv_buttonmatrix_get_selected_button(keys);
    const char *text = id == LV_BUTTONMATRIX_BUTTON_NONE ? nullptr : lv_buttonmatrix_get_button_text(keys, id);
    if (!text || !ready()) return;
    auto &query = music.query;
    size_t n = strlen(query);
    if (!strcmp(text, "Clear"))
        n = 0;
    else if (!strcmp(text, "Delete")) {
        if (n) --n;
    } else if (n + 1 < sizeof(query) && (n || strcmp(text, "Space")))
        query[n++] = !strcmp(text, "Space") ? ' ' : text[0];
    else
        return;
    query[n] = '\0';
    show_query();
    char rest[DECK_SPOTIFY_QUERY + 8];
    snprintf(rest, sizeof(rest), ",\"q\":\"%s\"", query);
    say("search", rest);
}
static void volume_touch(lv_event_t *event) {
    if (!lv_indev_active() || !ready() || bar.volume < 0) return;
    const bool released = lv_event_get_code(event) == LV_EVENT_RELEASED;
    lv_area_t area;
    lv_obj_get_coords(bar.level, &area);
    const int level = LV_CLAMP(0, (touch_point().x - area.x1) * 100 / LV_MAX(1, area.x2 - area.x1), 100);
    bar.volume_hold = millis() + HoldMs;
    if (level == bar.volume && !released) return;
    bar.volume = level;
    show_level(level);
    if (!released && millis() - bar.volume_sent < SendMs) return;
    bar.volume_sent = millis();
    say("volume", level);
}
static void swiped(lv_event_t *) {
    const lv_dir_t dir = take_swipe(LV_DIR_RIGHT | LV_DIR_TOP | LV_DIR_BOTTOM);
    if (dir == LV_DIR_NONE) return;
    if (dir != LV_DIR_RIGHT) {
        if (ready()) turn(dir == LV_DIR_TOP ? 1 : -1);
    } else if (list.open && ready())
        say("back");
    else
        set_view(ViewKeys);
}

/* ---- Building ---- */
static lv_obj_t *line_pill(int x, int w, const char *icon, const char *text, MusicAction action) {
    auto *item = pill(music.all, x, LineY, w, LineH, icon, text, action_pressed, action);
    lv_obj_set_ext_click_area(item, 8); /* less than other pills: they sit close together */
    return item;
}
/* The tabs, and the line under them: Back and Play for an opened list, its name or the search's words, and the pages.
 * */
static void build_top() {
    static const char *const Names[Tabs] = {"Playlists", "Albums", "Liked", "Recent", "Search", "Devices"};
    constexpr int TabW = (ContentW - (Tabs - 1) * Gap) / Tabs, ArrowW = 70, PagesW = 125, PlayAllW = 138;
    constexpr int DownX = ContentW - ArrowW, PagesX = DownX - PagesW, UpX = PagesX - ArrowW,
                  PlayAllX = UpX - PlayAllW - Gap;
    const lv_font_t *name_font = &fq_font_dejavu_30, *small = &fq_font_dejavu_24;
    for (int i = 0; i < Tabs; ++i) {
        auto *tab = music.tabs[i] = button(music.all, i * (TabW + Gap), Top, TabW, TabH, 18, Card, tab_pressed, i);
        pressed_bg(tab, RailOn);
        caption(tab, Names[i], TabW, &fq_font_dejavu_bold_24, Soft);
    }
    auto line_y = [](const lv_font_t *font) { return LineY + (LineH - lv_font_get_line_height(font)) / 2; };
    music.back = line_pill(0, 110, nullptr, "Back", Back);
    music.down = line_pill(DownX, ArrowW, "lc:e06d", nullptr, PageDown);
    music.pages = centered(label(music.all, "", PagesX, line_y(small), PagesW, small, Muted));
    music.up = line_pill(UpX, ArrowW, "lc:e070", nullptr, PageUp);
    music.play_all = line_pill(PlayAllX, PlayAllW, nullptr, "Play all", PlayAll);
    music.heading = label(music.all, "", 0, line_y(name_font), PlayAllX - 140, name_font, Text);
}
/* The search's letters, on one side so one hand reaches them all. */
static void build_letters() {
    static const char *const Letters[] = {"a", "b",  "c", "d",  "e", "f",  "\n",    "g",      "h",     "i", "j",  "k",
                                          "l", "\n", "m", "n",  "o", "p",  "q",     "r",      "\n",    "s", "t",  "u",
                                          "v", "w",  "x", "\n", "y", "z",  "0",     "1",      "2",     "3", "\n", "4",
                                          "5", "6",  "7", "8",  "9", "\n", "Space", "Delete", "Clear", ""};
    auto *keys = music.keys = lv_buttonmatrix_create(music.all);
    lv_buttonmatrix_set_map(keys, Letters);
    flat(keys, Bg);
    lv_obj_set_pos(keys, 0, RowsY);
    lv_obj_set_size(keys, KeysW, SpotifyBarY - RowsY - Gap);
    lv_obj_set_style_pad_all(keys, 0, 0);
    lv_obj_set_style_pad_row(keys, 8, 0);
    lv_obj_set_style_pad_column(keys, 8, 0);
    lv_obj_set_style_radius(keys, 0, 0);
    lv_obj_set_style_text_font(keys, &fq_font_dejavu_bold_24, 0);
    lv_obj_set_style_bg_color(keys, lv_color_hex(Card), LV_PART_ITEMS);
    lv_obj_set_style_bg_opa(keys, LV_OPA_COVER, LV_PART_ITEMS);
    lv_obj_set_style_bg_color(keys, lv_color_hex(PressedBg), LV_PART_ITEMS | LV_STATE_PRESSED);
    lv_obj_set_style_text_color(keys, lv_color_hex(Text), LV_PART_ITEMS);
    lv_obj_set_style_radius(keys, 15, LV_PART_ITEMS);
    lv_obj_set_style_shadow_width(keys, 0, LV_PART_ITEMS);
    lv_obj_set_style_border_width(keys, 0, LV_PART_ITEMS);
    lv_obj_set_gesture_bubble(keys, false);
    on(keys, {LV_EVENT_VALUE_CHANGED}, letter_pressed);
    lv_obj_set_hidden(keys, true);
}
/* The whole row is the target; its right end plays a playlist or album without opening it. set_width places the rest.
 * */
static void build_rows() {
    const lv_font_t *name_font = &fq_font_dejavu_30, *small = &fq_font_dejavu_24;
    const int name_h = lv_font_get_line_height(name_font), small_h = lv_font_get_line_height(small),
              y = (RowH - name_h - small_h) / 2;
    music.area = cards[ViewSpotify] = clear_box(music.all, 0, RowsY, ContentW, SpotifyBarY - RowsY);
    for (int r = 0; r < Rows; ++r) {
        auto &to = rows[r];
        auto *row = to.row = button(music.area, 0, r * RowPitch, ContentW, RowH, 20, Card, row_pressed, r);
        pressed_bg(row, RailOn);
        to.title = label(row, "", TextX, y, 0, name_font, Text);
        to.sub = label(row, "", TextX, y + name_h, 0, small, Muted);
        to.right = right_aligned(label(row, "", 0, (RowH - small_h) / 2, RightW, small, Dim));
        to.play = glyph(row, "lc:e13c", 0, RowH / 2, 35, Accent);
        lv_obj_set_hidden(row, true);
        bsp_display_cull_children(row);
    }
    music.note = centered(label(music.area, "", 0, 188, ContentW, name_font, Muted));
}
static void build_bar() {
    static const struct {
        MusicAction action;
        const char *icon;
    } Buttons[] = {
        {Shuffle, "lc:e15e"}, {Previous, "lc:e15f"}, {Toggle, "lc:e13c"}, {Next, "lc:e160"}, {Like, "lc:e0f2"}};
    constexpr int ButtonsX = VolumeX - 5 * ButtonW - 15, WordsX = 23, WordsW = ButtonsX - 33, TimeW = 170;
    constexpr int LevelY = 10, LevelH = 70, Thick = 28;
    const lv_font_t *bold = &fq_font_dejavu_bold_24, *small = &fq_font_dejavu_24;
    const int second_y = 12 + lv_font_get_line_height(bold);
    auto *card = box(music.all, 0, SpotifyBarY, ContentW, BarH, 23, Card);
    bar.song = label(card, "", WordsX, 12, WordsW, bold, Text);
    bar.artist = label(card, "", WordsX, second_y, WordsW - 175, small, Muted);
    bar.time = right_aligned(label(card, "", WordsX + WordsW - TimeW, second_y, TimeW, small, Dim));
    int x = ButtonsX;
    for (const auto &from : Buttons) {
        const bool toggle = from.action == Toggle;
        auto *item = bar.buttons[from.action] = button(card, x, 9, ButtonW, 72, 36, Card, action_pressed, from.action);
        pressed_bg(item, RailOn);
        bar.icons[from.action] = glyph(item, from.icon, ButtonW / 2, 36, toggle ? 40 : 33, toggle ? Text : Soft);
        x += ButtonW;
    }
    auto *level = bar.level = clear_box(card, VolumeX, LevelY, VolumeW, LevelH);
    lv_obj_set_clickable(level, true);
    lv_obj_set_gesture_bubble(level, false);
    box(level, 0, (LevelH - Thick) / 2, VolumeW, Thick, Thick / 2, Bg);
    bar.level_fill = box(level, 0, (LevelH - Thick) / 2, Thick, Thick, Thick / 2, Cyan);
    on(level, {LV_EVENT_PRESSED, LV_EVENT_PRESSING, LV_EVENT_RELEASED}, volume_touch);
    bar.level_text = right_aligned(
        label(card, "", ContentW - 105, LevelY + (LevelH - lv_font_get_line_height(small)) / 2, 90, small, Soft));
    bar.done = box(music.all, 0, SpotifyBarY + BarH - 4, 0, 4, 0, Accent); /* how far the song is */
}
void build_spotify() {
    auto *root = views[ViewSpotify];
    take_gestures(root, swiped);
    music.all = clear_box(root, Pad, 0, ContentW, H);
    build_top();
    build_letters();
    build_rows();
    build_bar();
#if UI_FAST_ROWS
    add_fast_rows(root, draw_rows);
#endif
    show_tab();
    show_level(-1);
    set_width(ContentW);
    show_now();
    show_list();
    add_offline_card(music.all);
    for (auto *parent : {music.all, music.area, music.keys}) bsp_display_cull_children(parent);
}
} // namespace ui
