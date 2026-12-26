/* Opening a screen draws all of it at once, which on a full one takes longer than a scan of the panel. So each screen
 * is drawn ahead into a picture, a band at a time in scans with nothing else to draw, and opening it copies that
 * picture onto the glass (bsp_display_show_picture, as the keys do). The widgets are then drawn over it, a strip a
 * scan: a picture that missed a change is right again within a few frames. Without a fresh picture the screen is drawn
 * as usual. */
#include "lvgl_private.h"
#include "screens.h"
#include "time_service.h"
#include "esp_heap_caps.h"

namespace ui {
/* The T3 screen has two pictures: the list of threads under its own number, and the opened thread. */
constexpr int DrawerPicture = ViewCount, ThreadPicture = ViewCount + 1, PictureCount = ViewCount + 2;
constexpr int BandRows = 40, HealStrips = 8, SweepStrips = 4;
constexpr uint32_t QuietMs = 150;               /* a screen is drawn once nothing on it changed for this long */
constexpr uint32_t LateUs = 2500, StepsMs = 6;  /* of a scan's 16.6 ms: too far in to begin work, and about half */
constexpr size_t SpareBytes = 6u * 1024 * 1024; /* PSRAM left for key images and long messages */
struct Freshness {
    bool stale = true;
    uint32_t changed = 0;
};
struct ViewPicture {
    lv_draw_buf_t *picture = nullptr;
    uint32_t signature = 0;
    Freshness is;
};
static ViewPicture pictures[PictureCount];
static Freshness held[PictureCount];
/* The picture being made */
static struct {
    int target = -1, y = 0;
    uint32_t changed = 0;
    lv_draw_buf_t *band = nullptr;
} job;
/* The widgets drawn over the picture on the glass */
static struct {
    int target = -1, strip = 0, wait = 0;
    bool drawing = false;
} heal;
/* A screen drawn in strips without one */
static struct {
    lv_obj_t *obj = nullptr;
    int strip = 0;
} sweep_over;
static bool unsupported = false, no_room = false;
static uint32_t idle_at = 0;
static bool idle_seen = false;

bool idle_running() { return idle_seen && millis() - idle_at < 250; }
static bool thread_open() { return t3_open_id()[0]; }
/* The keys keep pictures of their own (key_swipe.cpp). The PC screen draws in time as it is, and its numbers change
 * every second. */
static lv_obj_t *pictured(int i) {
    switch (i) {
        case ViewKeys:
        case ViewCouch:
        case ViewStatus: return nullptr;
        case DrawerPicture: return drawer;
        case ThreadPicture: return views[ViewT3];
        default: return views[i];
    }
}
/* The one on the glass, or behind the clock. */
static int shown_picture() {
    return drawer_open() ? DrawerPicture : view == ViewT3 && thread_open() ? ThreadPicture : view;
}
static void end_job() {
    if (job.band) lv_draw_buf_destroy(job.band);
    job.band = nullptr;
    job.target = -1;
}
void drop_view_pictures() {
    end_job();
    for (auto &kept : pictures) {
        drop_picture(kept.picture);
        kept.is = {true, millis()};
    }
}
/* What a screen shows, as versions: another value means the picture is old. Changes on the glass mark it themselves. */
static uint32_t signature_of(int i) {
    Hash hash;
    hash.add(lv_subject_get_int(link_subject));
    switch (i) {
        case ViewT3: t3_list_signature(hash); break;
        case ThreadPicture: t3_thread_signature(hash); break;
        case ViewMixer: hash.add(deck_model_faders_version()); break;
        case ViewTodo: todo_signature(hash); break;
        case ViewDiscord: hash.add(deck_model_discord_version()); break;
        case ViewSpotify: spotify_signature(hash); break;
        case DrawerPicture: drawer_signature(hash); break;
    }
    return hash.value;
}
/* The widgets of a screen that is not showing, brought up to date as opening it would. */
static void sync_hidden(int i) {
    switch (i) {
        case ViewT3:
            if (t3_list_old()) sync_t3_list();
            break;
        case ThreadPicture: sync_t3_thread(); break;
        case ViewMixer: update_mixer(); break;
        case ViewTodo: open_todo(); break;
        case ViewDiscord: sync_discord(); break;
        case ViewSpotify: sync_spotify(); break;
        case DrawerPicture: sync_drawer(); break;
    }
    lv_obj_update_layout(pictured(i));
}
/* `area` of `obj` (which may be hidden) into `band`, on the deck's background: what lv_snapshot does, for a part. */
void draw_band(lv_obj_t *obj, lv_draw_buf_t *band, const lv_area_t &area) {
    lv_display_t *display = lv_obj_get_display(obj);
    lv_layer_t layer;
    lv_layer_init(&layer);
    layer.draw_buf = band;
    layer.display = display;
    layer.color_format = LV_COLOR_FORMAT_RGB565;
    layer.buf_area = layer._clip_area = layer.phy_clip_area = area;
    lv_draw_unit_send_event(nullptr, LV_EVENT_CHILD_CREATED, &layer);
    lv_display_t *before = lv_refr_get_disp_refreshing();
    lv_layer_t *head = display->layer_head;
    display->layer_head = &layer;
    lv_refr_set_disp_refreshing(display);
    lv_draw_fill_dsc_t fill;
    lv_draw_fill_dsc_init(&fill);
    fill.color = lv_color_hex(Bg);
    lv_draw_fill(&layer, &fill, &area);
    lv_obj_redraw(&layer, obj);
    layer.all_tasks_added = true;
    while (layer.draw_task_head) {
#if LV_USE_OS
        lv_draw_dispatch_wait_for_request();
#endif
        lv_draw_dispatch();
    }
    display->layer_head = head;
    lv_refr_set_disp_refreshing(before);
    lv_draw_unit_send_event(nullptr, LV_EVENT_SCREEN_LOAD_START, &layer);
    lv_draw_unit_send_event(nullptr, LV_EVENT_CHILD_DELETED, &layer);
}

/* ---- Making them ---- */
/* The next picture that is due, begun. */
static void begin_job() {
    if (unsupported) return;
    const uint32_t now = millis();
    for (int i = 0; i < PictureCount; ++i) {
        auto &kept = pictures[i];
        lv_obj_t *obj = pictured(i);
        /* The list cannot be drawn while a thread is open over it (its picture stays good), nor a thread that is not.
         * */
        if (!obj || (i == ViewT3 && thread_open()) || (i == ThreadPicture && !thread_open())) continue;
        const uint32_t signature = signature_of(i);
        if (signature != kept.signature) {
            kept.signature = signature;
            kept.is = {true, now};
        }
        if (!kept.is.stale || now - kept.is.changed < QuietMs || (i == ThreadPicture && t3_job_running())) continue;
        const int32_t w = lv_obj_get_width(obj), h = lv_obj_get_height(obj);
        if (!kept.picture) {
            if (no_room && now % 5000 > 20) continue; /* looks again now and then */
            no_room = heap_caps_get_free_size(MALLOC_CAP_SPIRAM) < static_cast<size_t>(w) * h * 2 + SpareBytes;
            if (no_room) continue;
            kept.picture = lv_draw_buf_create(w, h, LV_COLOR_FORMAT_RGB565, LV_STRIDE_AUTO);
            if (!kept.picture) continue;
            if (!bsp_display_picture_begin(kept.picture)) {
                drop_picture(kept.picture);
                unsupported = true;
                return;
            }
        }
        job.band = lv_draw_buf_create(w, BandRows, LV_COLOR_FORMAT_RGB565, LV_STRIDE_AUTO);
        if (!job.band) return;
        job.target = i;
        job.y = 0;
        if (shown_picture() != i) sync_hidden(i);
        kept.signature = signature_of(i);
        job.changed = kept.is.changed;
        return;
    }
}
static void draw_next_band() {
    const int i = job.target;
    if ((i == ViewT3 || i == ThreadPicture) && (i == ThreadPicture) != thread_open()) {
        end_job();
        return;
    }
    auto &kept = pictures[i];
    lv_obj_t *obj = pictured(i);
    /* It changed meanwhile: again, later */
    if (kept.is.changed != job.changed || kept.signature != signature_of(i)) {
        end_job();
        return;
    }
    const int32_t h = lv_obj_get_height(obj), rows = LV_MIN(BandRows, h - job.y);
    lv_area_t area;
    lv_obj_get_coords(obj, &area);
    area.y1 += job.y;
    area.y2 = area.y1 + rows - 1;
    job.band->header.h = rows;
    draw_band(obj, job.band, area);
    bsp_display_picture_put(kept.picture, job.band, job.y);
    job.y += rows;
    if (job.y >= h) {
        kept.is.stale = false;
        end_job();
    }
}

/* ---- Showing them ---- */
/* Something drawn on the screen that shows: its picture is old. */
void picture_invalidated(lv_event_t *event) {
    const auto *area = static_cast<const lv_area_t *>(lv_event_get_param(event));
    const int i = shown_picture();
    if (heal.drawing || !area || lv_screen_active() != screen || (i != DrawerPicture && area->x2 < Rail)) return;
    pictures[i].is = {true, millis()};
}
/* Hiding one screen and showing another marks areas for redraw, which is no change to either. */
void pictures_hold() {
    for (int i = 0; i < PictureCount; ++i) held[i] = pictures[i].is;
}
static bool picture_ready(int i) {
    const auto &kept = pictures[i];
    return pictured(i) && kept.picture && !kept.is.stale && job.target != i && kept.signature == signature_of(i);
}
bool t3_list_picture_ready() { return picture_ready(ViewT3); }
bool view_needs_strips() {
    const int i = shown_picture();
    return pictured(i) && !picture_ready(i);
}
void pictures_open() {
    for (int i = 0; i < PictureCount; ++i) pictures[i].is = held[i];
    heal.target = -1;
    sweep_over.obj = nullptr;
    const int i = shown_picture();
    if (!picture_ready(i)) return;
    lv_obj_t *obj = pictured(i);
    lv_area_t area;
    lv_obj_get_coords(obj, &area);
    if (!bsp_display_show_picture(obj, &area, lv_color_hex(Bg), pictures[i].picture, area.x1)) return;
    heal.target = i;
    heal.strip = 0;
    heal.wait = 4;
}
/* The smallest object that holds both, on the same screen: `a` itself, or the nearest of its parents. */
static lv_obj_t *holding_both(lv_obj_t *a, lv_obj_t *b) {
    for (; lv_obj_get_parent(a); a = lv_obj_get_parent(a))
        for (lv_obj_t *at = b; at; at = lv_obj_get_parent(at))
            if (at == a) return a;
    return a;
}
/* `obj`, on the glass and changed all over with nothing marked, drawn a strip a scan from the top: whole, it could take
 * longer than a scan. Anything not showing is only marked, as LVGL would. A sweep still under way has nothing else marked
 * for what it has not reached: the new one covers both (a screen just opened, then a part of it built again). */
void draw_in_strips(lv_obj_t *obj) {
    if (idle_running() && lv_obj_is_visible(obj)) {
        if (sweep_over.obj && lv_obj_is_visible(sweep_over.obj)) obj = holding_both(obj, sweep_over.obj);
        sweep_over.obj = obj;
        sweep_over.strip = 0;
    } else
        lv_obj_invalidate(obj);
}
/* `part` 0.. of `parts` of the object, top to bottom. */
static void invalidate_strip(lv_obj_t *obj, int part, int parts) {
    lv_area_t area;
    lv_obj_get_coords(obj, &area);
    const int32_t top = area.y1, h = lv_area_get_height(&area);
    area.y1 = top + h * part / parts;
    area.y2 = top + h * (part + 1) / parts - 1;
    lv_obj_invalidate_area(obj, &area);
}
static void heal_step() {
    if (heal.target != shown_picture() || lv_screen_active() != screen) {
        heal.target = -1;
        return;
    }
    if (heal.wait-- > 0) return; /* the glass's other buffer takes the picture first (frame_pipe's sync_ahead) */
    heal.drawing = true;
    invalidate_strip(pictured(heal.target), heal.strip, HealStrips);
    heal.drawing = false;
    if (++heal.strip == HealStrips) heal.target = -1;
}

/* Each end of scan, after the touch is read and before the frame is drawn. With nothing to draw the scan is free. */
void idle_work(lv_event_t *) {
    const uint32_t start = millis();
    idle_at = start;
    idle_seen = true;
    const lv_display_t *display = lv_obj_get_display(screen);
    /* The UI's own work ran into this scan: a frame begun now would end past it, and so would each one after. What can
     * wait does, one scan. */
    if (bsp_display_scan_age_us() > LateUs) return;
    if (sweep_over.obj && !lv_obj_is_visible(sweep_over.obj)) sweep_over.obj = nullptr;
    if (sweep_over.obj) {
        invalidate_strip(sweep_over.obj, sweep_over.strip, SweepStrips);
        if (++sweep_over.strip == SweepStrips) sweep_over.obj = nullptr;
        return;
    }
    todo_scan();
    spotify_scan();
    /* An animation has not moved yet for this scan: it is about to mark what it draws. */
    if (display->inv_p || key_page_moving() || lv_anim_count_running()) return;
    if (heal.target >= 0) {
        heal_step();
        return;
    }
    measure_todo_ahead();
    do {
        if (t3_job_running())
            t3_job_step();
        else if (job.target < 0)
            begin_job();
        else
            draw_next_band();
    } while (!display->inv_p && !t3_job_ready() && (t3_job_running() || job.target >= 0) && millis() - start < StepsMs);
}

/* ---- Tiles ---- */
/* The board draws the screen in tiles (bsp_display_set_tile_cuts): cut along the lines between the cards of the screen
 * shown (the keys, faders or stat cards), each card is drawn whole once a frame, not in slices. Speed only: any cuts
 * give the same pixels. */
struct Cuts {
    int16_t at[24];
    int count;
    /* In order, each once. */
    void add(int32_t v) {
        if (v <= 0 || count >= static_cast<int>(sizeof(at) / sizeof(at[0]))) return;
        int i = 0;
        while (i < count && at[i] < v) ++i;
        if (i < count && at[i] == v) return;
        memmove(at + i + 1, at + i, sizeof(at[0]) * (count - i));
        at[i] = static_cast<int16_t>(v);
        ++count;
    }
    bool operator==(const Cuts &other) const {
        return count == other.count && !memcmp(at, other.at, sizeof(at[0]) * count);
    }
};
/* Full-width rows (1120 x 118): 4 equal columns (about 290 x 118 = 34K px, a draw buffer holds 40K) instead of cuts
 * along the cards, which would chop every row into 8 narrow slices. */
static void cut_columns(Cuts &xs) {
    for (int k = 1; k < 4; ++k) xs.add(Rail + k * (W - Rail) / 4);
}
/* From the `first` of the parent's children that show. */
static void cut_along(lv_obj_t *parent, int first, Cuts *xs, Cuts &ys) {
    const int count = static_cast<int>(lv_obj_get_child_count(parent));
    for (int i = first; i < count; ++i) {
        lv_obj_t *card = lv_obj_get_child(parent, i);
        if (lv_obj_is_hidden(card)) continue;
        lv_area_t at;
        lv_obj_get_coords(card, &at);
        if (xs) xs->add(at.x1);
        ys.add(at.y1);
    }
}
/* Lists drawn a tile at a time (draw_fast_rows) need no cut at each row: that made more tiles than LVGL keeps, and the
 * header, joined to the first row, was then drawn with it the slow way. As tall as a draw buffer holds. */
static void cut_list(lv_obj_t *list, Cuts &xs, Cuts &ys) {
    constexpr int TileH = 138;
    lv_area_t at;
    lv_obj_get_coords(list, &at);
    for (int32_t y = at.y1; y < LV_MIN(H, at.y2); y += TileH) ys.add(y);
    if (view == ViewT3) cut_along(list, t3_list_rows(), nullptr, ys); /* its buttons, after the rows */
    cut_columns(xs);
}
void update_tile_cuts() {
    static Cuts last_x{{}, -1}, last_y{{}, -1};
    Cuts xs{}, ys{};
    const bool deck = lv_screen_active() == screen,
               fast_list = view == ViewT3 || view == ViewTodo || view == ViewSpotify;
    lv_obj_t *area =
        !deck || (view == ViewKeys && key_page_moving()) || (view == ViewT3 && thread_open()) ? nullptr : cards[view];
    if (deck) xs.add(Rail);
    if (deck && drawer_open()) {
        cut_along(drawer, 0, nullptr, ys);
        cut_columns(xs);
    } else {
        if (deck && view == ViewSpotify) ys.add(SpotifyBarY);
        if (area && fast_list)
            cut_list(area, xs, ys);
        else if (area)
            cut_along(area, 0, &xs, ys);
        else
            for (int32_t x = 160; x < W; x += 160) xs.add(x); /* no cards: columns about a key wide */
    }
    if (xs == last_x && ys == last_y) return;
    last_x = xs;
    last_y = ys;
    bsp_display_set_tile_cuts(xs.at, xs.count, ys.at, ys.count);
}
} // namespace ui
