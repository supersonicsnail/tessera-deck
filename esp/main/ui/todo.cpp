/* The to-do list (Google Tasks, through the PC). It lives on the panel too, so it works and takes ticks with the PC
 * away (no offline card). Eight rows to a page, built once and filled in place, so a tick redraws one row. */
#include "fast_draw.h"
#include "screens.h"
#include "time_service.h"
#include <algorithm>
#include <cstdio>

namespace ui {
constexpr int Rows = 8, RowGap = 10, RowH = (BodyH - (Rows - 1) * RowGap) / Rows;
constexpr int TitleX = 105, StarW = 50,
              DueRoom = 313; /* in a row: a star before an important title, the day after it */
constexpr int ArrowW = 80, PageW = 105, ClearW = 213, UpX = Pad + ContentW - 2 * ArrowW - PageW;
/* A tick crosses the item out where it is; it moves to the foot a moment later, so the row does not jump from under
 * the finger. */
constexpr uint32_t SettleMs = 1200;
struct TodoRow {
    lv_obj_t *row, *ring, *tick, *star, *text, *due;
    uint32_t seen = 0;
};
static TodoRow rows[Rows];
EXT_RAM_BSS_ATTR static deck_todo_t items[DECK_TODO_MAX];
static struct {
    lv_obj_t *area, *summary, *clear, *up, *down, *pages, *empty, *empty_icon, *empty_title, *empty_hint;
    int order[DECK_TODO_MAX]{}, count = 0, page = 0;
    char order_ids[DECK_TODO_MAX][9]{};
    uint32_t version = 0, settle_at = 0;
    int today = -1;
    bool linked = false, settling = false;
    ChangedRows changed;
} todo;

/* Days since 1970-01-01 of a yyyymmdd day (H. Hinnant's days_from_civil). */
static int days_of(int32_t ymd) {
    int y = ymd / 10000;
    const int m = ymd / 100 % 100, d = ymd % 100;
    y -= m <= 2;
    const int era = (y >= 0 ? y : y - 399) / 400, yoe = y - era * 400,
              doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1, doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}
/* When it is due, in words, and its colour: late red, today amber. Without a clock only the date. */
static uint32_t due_text(int32_t due, int32_t today, char *out, size_t size) {
    static const char *const Months[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                         "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    static const char *const Days[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
    out[0] = 0;
    if (!due) return Muted;
    const int year = static_cast<int>(due / 10000), month = static_cast<int>(due / 100 % 100),
              day = static_cast<int>(due % 100);
    char date[24];
    if (today && year != today / 10000)
        snprintf(date, sizeof(date), "%d %s %d", day, Months[month - 1], year);
    else
        snprintf(date, sizeof(date), "%d %s", day, Months[month - 1]);
    const int away = today ? days_of(due) - days_of(today) : 0;
    if (!today || away >= 7) {
        snprintf(out, size, "%s", date);
        return Muted;
    }
    if (away < -1) {
        snprintf(out, size, "Late \xC2\xB7 %s", date);
        return Red;
    }
    /* Counted from 1970-01-01, a Thursday */
    if (away > 1) {
        snprintf(out, size, "%s", Days[(days_of(due) % 7 + 11) % 7]);
        return Muted;
    }
    static const struct {
        const char *word;
        uint32_t color;
    } Near[] = {{"Yesterday", Red}, {"Today", Amber}, {"Tomorrow", Soft}};
    snprintf(out, size, "%s", Near[away + 1].word);
    return Near[away + 1].color;
}

/* ---- The order ---- */
/* Open ones first: important, then by the day they are due (none last), then Google's order. Done ones at the foot. */
static void sort_items() {
    for (int i = 0; i < todo.count; ++i) todo.order[i] = i;
    std::stable_sort(todo.order, todo.order + todo.count, [](int a, int b) {
        const auto &x = items[a], &y = items[b];
        if (x.done != y.done) return !x.done;
        if (x.done) return false;
        if (x.important != y.important) return x.important;
        constexpr int32_t Never = 99999999;
        return (x.due ? x.due : Never) < (y.due ? y.due : Never);
    });
}
static bool keep_order() {
    int kept[DECK_TODO_MAX]{};
    for (int k = 0; k < todo.count; ++k) {
        const auto *end = items + todo.count;
        const auto *found = std::find_if(items, items + todo.count,
                                         [k](const deck_todo_t &item) { return !strcmp(item.id, todo.order_ids[k]); });
        if (found == end) return false; /* the list changed under it: sort afresh */
        kept[k] = static_cast<int>(found - items);
    }
    memcpy(todo.order, kept, sizeof(int) * static_cast<size_t>(todo.count));
    return true;
}

/* ---- Rows ---- */
#if UI_FAST_ROWS
EXT_RAM_BSS_ATTR static bsp_text_row_t row_layout[Rows];
static bool fast[Rows]{};
static RowParts parts(int r) { return {rows[r].row, {rows[r].text, rows[r].due, rows[r].star}, 1}; }
static void prepare(int r, bool open) { fast[r] = open && prepare_row(row_layout[r], parts(r)); }
static void draw_list(lv_event_t *event) {
    static bool skipped = false;
    if (fast_rows_skipped(event, todo.area, skipped)) return;
    const int shown = LV_MIN(Rows, todo.count - todo.page * Rows);
    if (shown <= 0) return;
    draw_fast_rows(event,
                   {todo.area, shown, RowH + RowGap, H, row_layout,
                    [](int r) { return fast[r] ? place_row(row_layout[r], parts(r)) : nullptr; },
                    [](int r) { return rows[r].ring; }},
                   skipped);
}
#else
static void prepare(int, bool) {}
#endif
static int title_x(bool important) { return TitleX + (important ? StarW : 0); }
static void set_row(int r, const deck_todo_t *item) {
    const auto &row = rows[r];
    lv_obj_set_hidden(row.row, !item);
    if (!item) {
        prepare(r, false);
        return;
    }
    set_bg(row.ring, item->done ? Accent : Card);
    set_color(row.ring, LV_STYLE_BORDER_COLOR,
              item->waiting ? Amber
              : item->done  ? Accent
                            : Line); /* amber: not in Google yet */
    lv_obj_set_hidden(row.tick, !item->done);
    lv_obj_set_hidden(row.star, !item->important);
    const int x = title_x(item->important);
    if (lv_obj_get_x_aligned(row.text) != x) {
        lv_obj_set_x(row.text, x);
        lv_obj_set_width(row.text, ContentW - x - DueRoom);
    }
    set_text(row.text, item->title);
    set_text_color(row.text, item->done ? Muted : Text);
    const lv_text_decor_t decor = item->done ? LV_TEXT_DECOR_STRIKETHROUGH : LV_TEXT_DECOR_NONE;
    if (lv_obj_get_style_text_decor(row.text, LV_PART_MAIN) != decor) lv_obj_set_style_text_decor(row.text, decor, 0);
    char words[32];
    const uint32_t color = due_text(item->done ? 0 : item->due, LV_MAX(0, todo.today), words, sizeof(words));
    set_text(row.due, words);
    set_text_color(row.due, color);
    set_text_color(row.star, item->done ? Muted : Amber);
    prepare(r, !item->done);
}
/* Rows that say the same are left alone. */
static void fill_rows() {
    uint32_t changed = 0;
    marks_off(todo.area);
    for (int r = 0; r < Rows; ++r) {
        const int k = todo.page * Rows + r;
        const deck_todo_t *item = k < todo.count ? &items[todo.order[k]] : nullptr;
        Hash hash;
        hash.add(item != nullptr);
        if (item) {
            hash.add(item->done);
            hash.add(item->waiting);
            hash.add(item->important);
            hash.add(static_cast<uint32_t>(item->due));
            hash.add(static_cast<uint32_t>(todo.today));
            hash.text(item->title);
        }
        if (hash.value == rows[r].seen) continue;
        rows[r].seen = hash.value;
        changed |= 1u << r;
        set_row(r, item);
    }
    todo.changed.filled(todo.area, changed);
}
void todo_scan() { todo.changed.scan(todo.area); }
/* The titles of the other pages, one a call, so that turning to them does not measure eight at once. */
void measure_todo_ahead() {
    static uint32_t version = 0;
    static int next = 0;
    if (version != todo.version) {
        version = todo.version;
        next = 0;
    }
    if (next >= todo.count) return;
    const auto &item = items[next++];
    if (!item.done) measure_title(item.title, ContentW - title_x(item.important) - DueRoom, &fq_font_dejavu_30);
}

/* ---- The list as a whole ---- */
static int page_count() { return LV_MAX(1, (todo.count + Rows - 1) / Rows); }
/* The header: how many are left and late, and what has not reached Google yet. */
static void show_summary(bool auth, bool trouble) {
    int open = 0, late = 0;
    for (int i = 0; i < todo.count; ++i)
        if (!items[i].done) {
            ++open;
            late += todo.today > 0 && items[i].due && items[i].due < todo.today;
        }
    const int waiting = deck_model_todo_waiting();
    char summary[96] = "";
    uint32_t tone = Muted;
    if (trouble) {
        snprintf(summary, sizeof(summary), "%s", auth ? "Sign-in needed on the PC" : "Google Tasks not answering");
        tone = Amber;
    } else if (waiting && !todo.linked) {
        snprintf(summary, sizeof(summary), "%d %s saved until the PC is back", waiting,
                 waiting == 1 ? "change" : "changes");
        tone = Amber;
    } else if (late) {
        snprintf(summary, sizeof(summary), "%d left \xC2\xB7 %d late", open, late);
        tone = Red;
    } else if (todo.count)
        snprintf(summary, sizeof(summary), open ? "%d left" : "All done", open);
    set_text(todo.summary, summary);
    set_text_color(todo.summary, tone);
    lv_obj_set_hidden(todo.clear, open == todo.count);
}
static void show_pages() {
    const int pages = page_count();
    const int clear_x = (pages > 1 ? UpX - 45 : Pad + ContentW) - ClearW; /* left of the arrows when they show */
    if (lv_obj_get_x_aligned(todo.clear) != clear_x) lv_obj_set_x(todo.clear, clear_x);
    for (auto *shown : {todo.up, todo.down, todo.pages}) lv_obj_set_hidden(shown, pages < 2);
    if (pages < 2) return;
    char page[32];
    snprintf(page, sizeof(page), "%d / %d", todo.page + 1, pages);
    set_text(todo.pages, page);
    arrow_look(todo.up, todo.page > 0);
    arrow_look(todo.down, todo.page < pages - 1);
}
/* An empty list says why. */
static void show_empty(bool auth, const char *problem, bool synced) {
    lv_obj_set_hidden(todo.empty, todo.count > 0);
    if (todo.count) return;
    const bool trouble = auth || problem[0];
    set_text(todo.empty_title, auth      ? "Sign in to Google Tasks"
                               : trouble ? "Google Tasks is not answering"
                               : synced  ? "Nothing to do"
                                         : "No list yet");
    set_text(todo.empty_hint, auth      ? "In the Tessera app on the PC, open Settings and choose Sign in under To-do"
                              : trouble ? problem
                              : synced  ? "Tasks you add in Google Tasks show up here"
                                        : "The list comes from Google Tasks through the Tessera app on the PC");
    set_text_color(todo.empty_title, trouble ? Amber : Muted);
    set_text_color(todo.empty_icon, trouble ? Amber : Line);
}
static void sync_todo() {
    todo.version = deck_model_todo_version();
    todo.today = time_service_today();
    todo.count = deck_model_todo(items, DECK_TODO_MAX);
    if (todo.settling && due(todo.settle_at)) todo.settling = false;
    if (!todo.settling || !keep_order()) sort_items();
    for (int k = 0; k < todo.count; ++k) memcpy(todo.order_ids[k], items[todo.order[k]].id, sizeof(todo.order_ids[k]));
    todo.page = LV_CLAMP(0, todo.page, page_count() - 1);
    fill_rows();
    char problem[96], synced[8];
    bool auth = false;
    deck_model_todo_status(problem, sizeof(problem), &auth, synced, sizeof(synced));
    todo.linked = host_linked();
    show_summary(auth, auth || problem[0]);
    show_pages();
    show_empty(auth, problem, synced[0]);
}
void open_todo() {
    todo.settling = false;
    sync_todo();
}
/* The list follows while it shows, and at midnight (late and today move); a tick settles to its place. */
void update_todo() {
    if (view != ViewTodo) return;
    if (todo.version != deck_model_todo_version() || time_service_today() != todo.today ||
        host_linked() != todo.linked || (todo.settling && due(todo.settle_at)))
        sync_todo();
}
void todo_signature(Hash &hash) {
    hash.add(deck_model_todo_version());
    hash.add(todo.page);
    hash.add(time_service_today());
    hash.add(todo.settling);
}
int todo_page() { return todo.page; }
void set_todo_page(int page) { todo.page = page; }

/* ---- Touch ---- */
static void row_pressed(lv_event_t *event) {
    const int r = slot_of(event), k = todo.page * Rows + r;
    if (k >= todo.count || deck_model_locked()) return;
    /* Refused: too many changes wait for the PC */
    if (!deck_model_todo_toggle(items[todo.order[k]].id)) {
        shake(rows[r].row, 1);
        return;
    }
    todo.settling = true;
    todo.settle_at = millis() + SettleMs;
    sync_todo();
}
static void turn(int step) {
    if (todo.page + step < 0 || todo.page + step >= page_count()) {
        shake(todo.area, step);
        return;
    }
    todo.page += step;
    open_todo();
}
static void swiped(lv_event_t *) {
    const lv_dir_t dir = take_swipe(LV_DIR_RIGHT | LV_DIR_TOP | LV_DIR_BOTTOM);
    if (dir == LV_DIR_RIGHT)
        set_view(ViewKeys);
    else if (dir != LV_DIR_NONE)
        turn(dir == LV_DIR_TOP ? 1 : -1);
}
static void clear_pressed(lv_event_t *) {
    if (deck_model_locked()) return;
    /* Refused: too many changes wait for the PC */
    if (!deck_model_todo_clear_done()) {
        shake(todo.clear, 1);
        return;
    }
    open_todo();
}

/* ---- Building ---- */
static void build_row(int r) {
    constexpr int Ring = 45, Mid = RowH / 2, DueW = 250;
    const lv_font_t *text_font = &fq_font_dejavu_30;
    auto &to = rows[r];
    auto *row = to.row = button(todo.area, 0, r * (RowH + RowGap), ContentW, RowH, 20, Card, row_pressed, r);
    pressed_bg(row, RailOn);
    to.ring = box(row, 35, Mid - Ring / 2, Ring, Ring, Ring / 2, Card);
    border(to.ring, 3, Line);
    to.tick = glyph(to.ring, "lc:e06c", Ring / 2 - 3, Ring / 2 - 3, 30, Bg);
    to.star = glyph(row, "lc:e176", TitleX + 18, Mid, 33, Amber);
    to.text = label(row, "", TitleX, Mid - lv_font_get_line_height(text_font) / 2, ContentW - TitleX - DueRoom,
                    text_font, Text);
    to.due = right_aligned(label(row, "", ContentW - 35 - DueW, 0, DueW, &fq_font_dejavu_24, Muted));
    align_baseline(to.due, to.text);
    lv_obj_set_hidden(row, true);
    bsp_display_cull_children(row);
}
static void build_header(lv_obj_t *root) {
    const lv_font_t *title_font = &fq_font_dejavu_bold_34, *small = &fq_font_dejavu_24;
    auto *title = label(root, "To-do", Pad, head_text_y(title_font), LV_SIZE_CONTENT, title_font, Text);
    todo.summary = label(root, "", Pad + text_size("To-do", title_font).x + 25, 0, ContentW / 2, small, Muted);
    align_baseline(todo.summary, title);
    auto turner = [](lv_event_t *event) {
        if (!deck_model_locked()) turn(slot_of(event));
    };
    todo.down = pill(root, Pad + ContentW - ArrowW, HeadButtonY, ArrowW, HeadButtonH, "lc:e06d", nullptr, turner, 1);
    todo.pages = centered(label(root, "", UpX + ArrowW,
                                HeadButtonY + (HeadButtonH - lv_font_get_line_height(small)) / 2, PageW, small, Muted));
    todo.up = pill(root, UpX, HeadButtonY, ArrowW, HeadButtonH, "lc:e070", nullptr, turner, -1);
    todo.clear =
        pill(root, Pad + ContentW - ClearW, HeadButtonY, ClearW, HeadButtonH, nullptr, "Clear done", clear_pressed);
}
void build_todo() {
    auto *root = views[ViewTodo];
    build_header(root);
    auto *area = todo.area = cards[ViewTodo] = clear_box(root, Pad, BodyY, ContentW, BodyH);
    take_gestures(area, swiped);
    for (int r = 0; r < Rows; ++r) build_row(r);
#if UI_FAST_ROWS
    add_fast_rows(root, draw_list);
#endif
    todo.empty = clear_box(area, 0, 0, ContentW, BodyH);
    todo.empty_icon = glyph(todo.empty, ViewIcons[ViewTodo], ContentW / 2, 188, 90, Line);
    todo.empty_title = centered(label(todo.empty, "", 0, 263, ContentW, &fq_font_dejavu_bold_30, Muted));
    todo.empty_hint = centered(label(todo.empty, "", 75, 315, ContentW - 150, &fq_font_dejavu_24, Dim));
    bsp_display_cull_children(area);
}
} // namespace ui
