/* Swipes on the keys (docs/USING.md, "Swipes"): one finger sideways moves along the profile's pages, two fingers along
 * the profiles; inside a folder a swipe right is Back. The host moves and pushes the page; the panel only asks. A swipe
 * is never a tap on the key it started on.
 *
 * The page follows the finger. The host sends the pages either side of the shown one ahead (AD_CFG_BEGIN -1 / +1). Each
 * is built off the glass, on the shelf, and drawn once into a picture; so is the shown page, whenever it is quiet. A
 * sideways swipe then slides the two pictures under the finger, which costs a copy per frame, not a page of widgets.
 * When the swipe lands the built page takes the place of the shown one with nothing drawn again (its picture is the
 * same pixels), the page left is kept as the one the other way, and only then is the host told. */
#include "keys.h"
#include "lvgl_private.h" /* lv_cover_check_info_t */
#include "src/misc/cache/instance/lv_image_cache.h"

namespace ui {
struct Ahead {
    KeyPage *page = nullptr;
    uint32_t version = UINT32_MAX;
    int cols = 0, rows = 0;
    lv_draw_buf_t *picture = nullptr;
};
static Ahead pages_ahead[2];      /* [0] the page before (step -1), [1] the page after (+1) */
static lv_obj_t *shelf = nullptr; /* the screen the pages built ahead wait on */
static lv_obj_t *slide = nullptr; /* over the keys during a swipe: the two pages' pictures, drawn by slide_draw */
/* The page on the glass */
static struct {
    lv_draw_buf_t *picture = nullptr;
    bool stale = true;
    uint32_t changed = 0;
} shown;
struct Drag {
    lv_indev_t *indev = nullptr;
    lv_timer_t *timer = nullptr;
    int32_t press_x = 0, dx = 0, past_x[4]{};
    uint32_t past_t[4]{};
    int samples = 0, land_step = 0;
    bool on = false, landing = false, landed = false;
};
static Drag drag;
constexpr uint32_t QuietMs =
    300; /* the shown page is drawn into its picture once nothing on it changed for this long */

static Ahead &ahead(int step) { return pages_ahead[step < 0 ? 0 : 1]; }
static int32_t page_pitch() { return lv_obj_get_width(keys_area) + KeyGap; }
/* The bottom row of a 7 x 4 page stays put. */
static int moving_height() {
    return page->built_cols == 7 && page->built_rows == 4 ? 3 * (page->built_key_h + KeyGap) : BodyH;
}
bool key_page_moving() { return drag.on; }
void keys_changed() {
    shown.stale = true;
    shown.changed = millis();
}

/* ---- Pictures ---- */
void drop_picture(lv_draw_buf_t *&picture) {
    if (!picture) return;
    bsp_display_picture_forget(picture);
    lv_image_cache_drop(picture);
    lv_draw_buf_destroy(picture);
    picture = nullptr;
}
/* The page's keys on the deck's background: the pixels the glass shows there. None if they would not be (another size).
 * */
static lv_draw_buf_t *picture_of(lv_obj_t *area) {
    lv_display_t *display = lv_obj_get_display(keys_area);
    lv_display_enable_invalidation(display, false);
    lv_obj_set_style_bg_opa(area, LV_OPA_COVER, 0);
    lv_draw_buf_t *picture = lv_snapshot_take(area, LV_COLOR_FORMAT_RGB565);
    lv_obj_set_style_bg_opa(area, LV_OPA_TRANSP, 0);
    lv_display_enable_invalidation(display, true);
    if (!picture) return nullptr;
    if (static_cast<int32_t>(picture->header.w) != lv_obj_get_width(area) ||
        static_cast<int32_t>(picture->header.h) != lv_obj_get_height(area)) {
        lv_draw_buf_destroy(picture);
        return nullptr;
    }
    bsp_display_picture_turn(picture); /* drawn a column at a time on the turned stripes */
    return picture;
}
static void take_shown_picture() {
    drop_picture(shown.picture);
    shown.picture = picture_of(page->area);
    shown.stale = !shown.picture;
}
bool keys_picture_fresh() { return shown.picture && !shown.stale; }
void keep_keys_picture(bool fresh) { shown.stale = !fresh; }
/* The keys come back as their picture when nothing on them changed since: one DMA2D copy in place of drawing every key,
 * so the frame fits a scan. LVGL draws the rest of the screen as usual. */
void show_keys_picture() {
    if (view != ViewKeys || drag.on || !keys_picture_fresh()) return;
    lv_area_t area;
    lv_obj_get_coords(keys_area, &area);
    bsp_display_show_picture(page->area, &area, lv_color_hex(Bg), shown.picture, area.x1);
}
void drop_key_pictures() {
    drop_picture(shown.picture);
    shown.stale = true;
    for (auto &side : pages_ahead) drop_picture(side.picture);
}
/* Anything drawn again over the keys makes the shown page's picture old, except while a finger is down: a key lit
 * under it goes dark again before a swipe takes the picture. What changes under a still finger marks it itself. */
static void keys_invalidated(lv_event_t *event) {
    /* Another view drawn where the keys sit is no change to them (hidden, they are never marked: whatever changes them
     * then says so itself, through keys_changed). */
    if (drag.on || view != ViewKeys || drawer_open()) return;
    const auto *area = static_cast<const lv_area_t *>(lv_event_get_param(event));
    lv_area_t keys;
    lv_obj_get_coords(keys_area, &keys);
    if (area && lv_area_is_on(area, &keys) && !touch_down()) keys_changed();
}
/* One page kept ahead brought up to date, or the shown page's picture, per call: each is a page of work. */
void keep_pages_ahead(bool keys_seen) {
    if (drag.on || touch_down()) return;
    const deck_grid_t grid = deck_model_grid();
    for (int step : {-1, 1}) {
        auto &side = ahead(step);
        const uint32_t version = deck_model_neighbour_version(step); /* before the copy, as in build_shown_page */
        if (side.version == version && side.cols == grid.cols && side.rows == grid.rows) continue;
        EXT_RAM_BSS_ATTR static deck_button_t list[DECK_MAX_BUTTONS];
        const int count = deck_model_neighbour(step, list, DECK_MAX_BUTTONS, nullptr, 0);
        side.version = version;
        side.cols = grid.cols;
        side.rows = grid.rows;
        drop_picture(side.picture);
        if (count < 0) continue; /* none that way, or not sent yet */
        lv_display_t *display = lv_obj_get_display(keys_area);
        lv_display_enable_invalidation(display, false);
        build_page_ahead(side.page, list, count);
        lv_display_enable_invalidation(display, true);
        side.picture = picture_of(side.page->area);
        return;
    }
    if (keys_seen && !keys_picture_fresh() && millis() - shown.changed >= QuietMs) take_shown_picture();
}
/* A page kept ahead that waits for an image the host has sent since is built again. */
void ahead_images_arrived() {
    static uint32_t generation = 0;
    if (deck_image_generation() == generation) return;
    generation = deck_image_generation();
    for (auto &side : pages_ahead)
        for (const auto &wait : side.page->image_wait)
            if (wait.icon[0] && deck_image_get(wait.icon)) {
                side.version = UINT32_MAX;
                break;
            }
}

/* ---- The slide ---- */
/* Where it shows the two pictures for drag.dx: [0] the shown page, [1] the page that way (or none). */
static lv_area_t slide_layout(lv_draw_buf_t *pictures[2], int32_t at[2]) {
    lv_area_t box;
    lv_obj_get_coords(slide, &box);
    const int step = drag.dx < 0 ? 1 : drag.dx > 0 ? -1 : 0;
    pictures[0] = shown.picture;
    pictures[1] = step ? ahead(step).picture : nullptr;
    at[0] = box.x1 + drag.dx;
    at[1] = at[0] + step * page_pitch();
    return box;
}
static void place_slide() {
    lv_obj_invalidate(slide);
    lv_draw_buf_t *pictures[2];
    int32_t at[2];
    const lv_area_t box = slide_layout(pictures, at);
    bsp_display_glide(slide, &box, lv_color_hex(Bg), pictures, at);
}
/* The slide covers the keys whole, so nothing under it is drawn: the pictures, and the background where they leave a
 * gap. */
static void slide_cover(lv_event_t *event) {
    lv_area_t box;
    lv_obj_get_coords(slide, &box);
    /* Set, not lv_event_set_cover_res(): that can only lower the answer, and the base said "not covered" (no
     * background). */
    if (lv_area_is_in(lv_event_get_cover_area(event), &box, 0))
        static_cast<lv_cover_check_info_t *>(lv_event_get_param(event))->res = LV_COVER_RES_COVER;
}
static void slide_draw(lv_event_t *event) {
    lv_layer_t *layer = lv_event_get_layer(event);
    lv_draw_buf_t *pictures[2];
    int32_t at[2];
    const lv_area_t box = slide_layout(pictures, at);
    const int32_t width = lv_area_get_width(&box);
    int32_t open_from = box.x1; /* the background goes where no picture is, left to right */
    auto background = [&](int32_t x1, int32_t x2) {
        if (x1 > x2) return;
        lv_draw_rect_dsc_t fill;
        lv_draw_rect_dsc_init(&fill);
        fill.bg_color = lv_color_hex(Bg);
        fill.radius = 0;
        const lv_area_t part = {x1, box.y1, x2, box.y2};
        lv_draw_rect(layer, &fill, &part);
    };
    const int first = at[1] < at[0] && pictures[1] ? 1 : 0;
    for (int n = 0; n < 2; ++n) {
        const int i = n ? 1 - first : first;
        if (!pictures[i]) continue;
        const lv_area_t place = {at[i], box.y1, at[i] + width - 1, box.y1 + lv_area_get_height(&box) - 1};
        background(open_from, LV_MIN(place.x1 - 1, box.x2));
        lv_draw_image_dsc_t image;
        lv_draw_image_dsc_init(&image);
        image.src = pictures[i];
        lv_draw_image(layer, &image, &place);
        open_from = LV_MAX(open_from, place.x2 + 1);
    }
    background(open_from, box.x2);
}

/* ---- The drag ---- */
static bool start_drag(lv_indev_t *indev, int step);
static void end_drag(int step);
/* The slide is at its end. Its last position is drawn from the pictures first (drag_tick waits for that frame): swapped
 * now, the page itself would be drawn for it, at many times the cost. */
static void slide_done(lv_anim_t *anim) {
    drag.land_step = static_cast<int>(reinterpret_cast<intptr_t>(lv_anim_get_user_data(anim)));
    drag.landed = true;
}
static void land(int step) {
    const int32_t pitch = page_pitch(), to = -step * pitch, left = LV_ABS(to - drag.dx);
    drag.landing = true;
    lv_anim_t anim;
    lv_anim_init(&anim);
    lv_anim_set_var(&anim, &drag);
    lv_anim_set_values(&anim, drag.dx, to);
    lv_anim_set_duration(&anim, LV_CLAMP(90, left * 260 / pitch, 260));
    lv_anim_set_path_cb(&anim, lv_anim_path_ease_out);
    lv_anim_set_exec_cb(&anim, [](void *, int32_t x) {
        drag.dx = x;
        place_slide();
    });
    lv_anim_set_user_data(&anim, slot_data(step));
    lv_anim_set_completed_cb(&anim, slide_done);
    lv_anim_start(&anim);
}
static void drag_tick() {
    if (!drag.on) return;
    if (drag.landed && lv_obj_get_display(keys_area)->inv_p == 0) {
        end_drag(drag.land_step);
        return;
    }
    if (drag.landing) return;
    lv_point_t point;
    lv_indev_get_point(drag.indev, &point);
    int32_t dx = point.x - drag.press_x;
    const int step = dx < 0 ? 1 : dx > 0 ? -1 : 0;
    const bool somewhere = step && ahead(step).picture;
    if (step && !somewhere) dx /= 4; /* nothing that way: the page gives a little and comes back */
    const int i = drag.samples % 4;
    drag.past_x[i] = point.x;
    drag.past_t[i] = millis();
    ++drag.samples;
    if (lv_indev_get_state(drag.indev) == LV_INDEV_STATE_PRESSED) {
        if (dx != drag.dx) {
            drag.dx = dx;
            place_slide();
        }
        return;
    }
    /* Let go: on to the next page past a quarter of the way, or on a flick; else back. */
    const int oldest = drag.samples >= 4 ? drag.samples % 4 : 0;
    const uint32_t dt = millis() - drag.past_t[oldest];
    const float speed =
        dt ? static_cast<float>(point.x - drag.past_x[oldest]) / dt : 0.f; /* px per ms, + to the right */
    const int32_t moved = LV_ABS(drag.dx);
    land(somewhere && (moved > page_pitch() / 4 || (speed * -step > 0.4f && moved > 38)) ? step : 0);
}
/* A sideways swipe on the keys, one finger, a page to go to that way, built and drawn: the slide starts. */
static bool start_drag(lv_indev_t *indev, int step) {
    if (drag.on || !ahead(step).picture || !can_send() || deck_model_dimmed()) return false;
    for (auto *tile : page->keys) /* the key the swipe started on is not pressed */
        if (tile && lv_obj_has_state(tile, LV_STATE_PRESSED)) lv_obj_send_event(tile, LV_EVENT_PRESS_LOST, indev);
    if (!keys_picture_fresh()) take_shown_picture();
    if (!shown.picture) return false;
    lv_display_t *display = lv_obj_get_display(keys_area);
    /* The picture in the page's place shows the same pixels: nothing to draw until it moves. */
    lv_display_enable_invalidation(display, false);
    lv_obj_set_height(slide, moving_height());
    lv_obj_set_hidden(slide, false);
    lv_obj_update_layout(slide);
    lv_display_enable_invalidation(display, true);
    drag = Drag{};
    drag.on = true;
    drag.indev = indev;
    drag.press_x =
        touch_start.x; /* the swipe is seen some way in: the page is that far along at once, under the finger */
    drag.timer = lv_timer_create([](lv_timer_t *) { drag_tick(); }, 5, nullptr);
    drag_tick();
    return true;
}
/* The page kept ahead takes the shown page's place; the one left waits on the shelf as the page the other way. */
static void swap_pages(int step, const deck_taken_t &taken) {
    auto &coming = ahead(step), &behind = ahead(-step);
    KeyPage *left = page, *spare = behind.page;
    lv_draw_buf_t *left_picture = shown.picture;
    lv_obj_set_parent(coming.page->area, keys_area);
    lv_obj_move_to_index(coming.page->area, 0);
    lv_obj_set_parent(left->area, shelf);
    page = coming.page;
    cards[ViewKeys] = page->area;
    shown.picture = coming.picture;
    coming.picture = nullptr;
    shown.stale = !shown.picture;
    drop_picture(behind.picture);
    /* Changed while the finger was down (rebuilds wait for the swipe): built again from the model, not kept. */
    behind.page = left;
    behind.picture = left_picture;
    behind.version = taken.left_current ? taken.behind_version : UINT32_MAX;
    coming.page = spare;
    coming.version = UINT32_MAX;
    answers_stale();
    keys_shown.buttons = taken.buttons_version;
    keys_shown.live = taken.live_version;
    keys_shown.image_missing = true;
    keys_shown.images = deck_image_generation() - 1; /* an image that came while it waited */
}
/* `step`: the page landed on, 0 when the page came back. */
static void end_drag(int step) {
    lv_display_t *display = lv_obj_get_display(keys_area);
    lv_timer_delete(drag.timer);
    bsp_display_glide(nullptr, nullptr, lv_color_hex(Bg), nullptr, nullptr); /* before any picture goes */
    deck_taken_t taken{};
    taken.buttons_version = keys_shown.buttons;
    taken.live_version = keys_shown.live;
    const bool took = step && deck_model_take_neighbour(step, ahead(step).version, &taken);
    lv_display_enable_invalidation(display, false);
    if (took) swap_pages(step, taken);
    lv_obj_set_hidden(slide, true);
    /* Placed in its new parent now: done when the screen is next drawn, the move would mark the whole page for drawing.
     * */
    lv_obj_update_layout(keys_area);
    lv_obj_update_layout(shelf);
    lv_display_enable_invalidation(display, true);
    for (auto &tile : page->images)
        if (tile.widget && tile.image && tile.image->frames.size() > 1)
            lv_obj_invalidate(tile.widget); /* moved on meanwhile */
    if (took && moving_height() < BodyH) {
        /* Live values or a legacy page may have different keys below the slide. */
        lv_area_t bottom;
        lv_obj_get_coords(keys_area, &bottom);
        bottom.y1 += moving_height();
        lv_obj_invalidate_area(keys_area, &bottom);
    }
    if (step) {
        if (!took) lv_obj_invalidate(keys_area); /* it changed meanwhile: the host draws it */
        send_nav("page", step);
    }
    drag = Drag{};
}

static void swipe(lv_event_t *) {
    auto *indev = lv_indev_active();
    if (!indev) return;
    confirm_stop(); /* any swipe, up and down too, cancels a confirm hold, even one that stays on the key */
    const lv_dir_t dir = lv_indev_get_gesture_dir(indev);
    if (dir != LV_DIR_LEFT && dir != LV_DIR_RIGHT) return;
    lv_indev_wait_release(indev);
    const int step = dir == LV_DIR_LEFT ? 1 : -1; /* the keys go left: the next page comes in from the right */
    const auto context = deck_model_context();
    if (several_fingers()) {
        /* One of two fingers came up: LVGL's point jumped to the other finger, which looks like a fast swipe. Not one.
         * */
        if (finger_now && finger_now() < finger_peak()) return;
        const int to = context.profile_no + step;
        if (context.profiles && (to < 1 || to > context.profiles)) {
            shake_profile(step);
            return;
        }
        await_profile(context.profile_no ? to : -1);
        send_nav("profile", step);
        return;
    }
    if (touch_start.y >= BodyY + moving_height()) return;
    const int to = context.page_no + step;
    const bool in_row = context.pages && !context.can_go_back; /* else a folder, or a host that gave no page row */
    if (!in_row || to < 1 || to > context.pages) {
        /* On the first page too: back to where a rail shortcut came from, if one did, so no shake. */
        if (step < 0)
            send_nav("back", -1);
        else if (in_row)
            shake_dots(step);
        return;
    }
    if (!start_drag(indev, step))
        send_nav("page", step); /* a page that follows the finger is told to the host when it lands */
}

void build_key_swipe() {
    take_gestures(keys_area, swipe); /* swipes end here (keys bubble them up), and may start between keys too */
    /* The page on the glass sits in keys_area; the pages built ahead wait on a screen that is never shown. */
    shelf = lv_obj_create(nullptr);
    flat(shelf, Bg);
    for (auto &kept : key_pages) {
        kept.area = clear_box(&kept == page ? keys_area : shelf, 0, 0, ContentW, BodyH);
        bsp_display_cull_children(kept.area);
    }
    cards[ViewKeys] = page->area;
    pages_ahead[0].page = &key_pages[1];
    pages_ahead[1].page = &key_pages[2];
    slide = clear_box(keys_area, 0, 0, ContentW, BodyH);
    lv_obj_set_hidden(slide, true);
    on(slide, {LV_EVENT_COVER_CHECK}, slide_cover);
    on(slide, {LV_EVENT_DRAW_MAIN}, slide_draw);
    lv_display_t *display = lv_obj_get_display(keys_area);
    lv_display_add_event_cb(display, keys_invalidated, LV_EVENT_INVALIDATE_AREA, nullptr);
    /* Each frame, just after the touch is read for it (sent by the board's pacer): the slide follows the finger in the
     * same frame. On its own 5 ms timer alone a move could miss a frame and skip a scan. */
    lv_display_register_vsync_event(display, [](lv_event_t *) { drag_tick(); }, nullptr);
}
} // namespace ui
