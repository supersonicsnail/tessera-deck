/* The keys: the grid the host pushes, each key in the slot its id names, so the panel shows what the editor shows. */
#include "keys.h"
#include "icon_pack.h"
#include "src/misc/cache/instance/lv_image_cache.h"
#include <cmath>
#include <cstdio>

namespace ui {
EXT_RAM_BSS_ATTR KeyPage key_pages[3];
KeyPage *page = &key_pages[0];
lv_obj_t *keys_area = nullptr;
KeyScale key_scale;
KeysShown keys_shown;

/* A key marked "confirm" sends its press only after this long a hold. */
constexpr uint32_t ConfirmMs = 600;
/* A pressed key stays highlighted until the host confirms it. Long multi-step
 * actions confirm late, so the highlight only gives up after this long. */
constexpr uint32_t PendingMs = 10000;
constexpr uint32_t DoneFadeMs = 200, AlertMs = 500, AskAgainMs = 60000;
constexpr int TitleTop = 1, TitleMiddle = 2, TitleHidden = 3; /* deck_button_t's title_position; else at the bottom */

static struct {
    lv_obj_t *title, *back, *chip, *chip_dot, *chip_text, *dots, *toast, *toast_text, *veil, *lock_pill;
} header;
static char profile_text[64] = "";
static uint32_t context_version = 0, toast_until = 0;
static bool toast_shown = false;
static int toast_for = 0;
/* By button id: a press waits for its answer; a new layout makes that answer stale, since the id then names
 * another key (a folder key's feedback arrives after the page it opened). Feedback nobody pressed for still shows. */
static bool awaiting[DECK_MAX_BUTTONS + 1]{}, stale[DECK_MAX_BUTTONS + 1]{};
static bool building_ahead = false; /* `page` points at a page kept ahead while it is built */

/* ---- Sizes: inside a key, lengths and type follow the key's own size ---- */
static int ks(int v) { return static_cast<int>(std::lround(v * key_scale.factor)); }
/* A key's icon stays at the font's own 60 px when the key is within 10% of that size: a scaled glyph is drawn through a
 * layer, which doubled the cost of drawing a page of 28 keys for 1 or 2 px of size nobody sees. */
static int key_icon_px() {
    const int px = ks(60);
    return px >= 54 && px <= 66 ? 60 : px;
}
/* `font`, or one size up. */
static const lv_font_t *fit_to(const lv_font_t *font, bool up) {
    static const lv_font_t *const Up[][2] = {
        {&fq_font_dejavu_16, &fq_font_dejavu_20},           {&fq_font_dejavu_20, &fq_font_dejavu_24},
        {&fq_font_dejavu_24, &fq_font_dejavu_30},           {&fq_font_dejavu_28, &fq_font_dejavu_34},
        {&fq_font_dejavu_bold_20, &fq_font_dejavu_bold_24}, {&fq_font_dejavu_bold_24, &fq_font_dejavu_bold_30},
        {&fq_font_dejavu_bold_28, &fq_font_dejavu_bold_34}};
    if (up)
        for (const auto &step : Up)
            if (font == step[0]) return step[1];
    return font;
}
static const lv_font_t *kfit(const lv_font_t *font) { return fit_to(font, key_scale.large); }
/* The editor's Text size and Bold. There is no bold 16 px font, so bold at 16 uses bold 20. */
static const lv_font_t *title_font(const deck_button_t &value) {
    const lv_font_t *plain = &fq_font_dejavu_16, *bold = &fq_font_dejavu_bold_20;
    switch (value.title_size) {
        case 20: plain = &fq_font_dejavu_20; break;
        case 24:
            plain = &fq_font_dejavu_24;
            bold = &fq_font_dejavu_bold_24;
            break;
        case 28:
            plain = &fq_font_dejavu_28;
            bold = &fq_font_dejavu_bold_28;
            break;
    }
    return fit_to(value.title_bold ? bold : plain, key_scale.large || key_scale.title_up);
}

/* ---- Presses ---- */
static void end_flash(int slot) {
    auto *tile = page->keys[slot];
    lv_anim_delete(tile, nullptr);
    page->flash_until[slot] = 0;
    lv_obj_set_style_bg_opa(tile, LV_OPA_COVER, 0);
}
/* Waiting for the PC the key just stays in its pressed colour: no pulse (it read as a second, pointless blink after
 * every tap). The answer ends it with one green flash, or red for a failure. */
static void flash(int slot, uint32_t color, uint32_t ms) {
    end_flash(slot);
    lv_obj_set_style_bg_color(page->keys[slot], lv_color_hex(color), 0);
    page->flash_until[slot] = millis() + ms;
    keys_changed();
}
/* The "done" answer: green at once, then back to the key's own colour over DoneFadeMs, so the key feels released the
 * moment the PC confirms (a solid half-second flash read as a slow release on the board). The key's colour rides in
 * the animation's user data. */
static void flash_done(int slot) {
    flash(slot, OkBg, 0);
    page->flash_until[slot] = 0; /* the fade puts the colour back, not the flash timer */
    lv_anim_t fade;
    lv_anim_init(&fade);
    lv_anim_set_var(&fade, page->keys[slot]);
    lv_anim_set_custom_exec_cb(&fade, [](lv_anim_t *anim, int32_t mix) {
        const auto base = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(lv_anim_get_user_data(anim)));
        lv_obj_set_style_bg_color(static_cast<lv_obj_t *>(anim->var),
                                  lv_color_mix(lv_color_hex(OkBg), lv_color_hex(base), static_cast<uint8_t>(mix)), 0);
    });
    lv_anim_set_user_data(&fade, reinterpret_cast<void *>(static_cast<uintptr_t>(page->base_bg[slot])));
    lv_anim_set_values(&fade, LV_OPA_COVER, LV_OPA_TRANSP);
    lv_anim_set_duration(&fade, DoneFadeMs);
    lv_anim_set_path_cb(&fade, lv_anim_path_ease_out);
    lv_anim_set_early_apply(&fade, false);
    lv_anim_set_completed_cb(&fade, [](lv_anim_t *) { keys_changed(); });
    lv_anim_start(&fade);
}
static void send_press(int slot, bool hold) {
    /* Without a host nothing runs the action: say so at once, and keep nothing back, or a PC that wakes from sleep
     * or answers late would run the press the panel just showed as refused. */
    if (!host_linked()) {
        flash(slot, AlertBg, AlertMs);
        return;
    }
    /* Refused when a new layout arrived since this grid was built: the key at this slot may belong to it. */
    const int id = page->ids[slot];
    if (!deck_model_record_touch(id, hold, keys_shown.buttons)) return;
    awaiting[id] = true;
    stale[id] = false;
    flash(slot, PressedBg, PendingMs);
}
static bool slot_used(int slot) { return slot >= 0 && slot < DECK_MAX_BUTTONS && page->ids[slot]; }
static void press(lv_event_t *event) {
    const int slot = slot_of(event);
    if (slot_used(slot) && !deck_model_locked()) send_press(slot, lv_event_get_code(event) == LV_EVENT_LONG_PRESSED);
}
void answers_stale() {
    for (int id = 0; id <= DECK_MAX_BUTTONS; ++id)
        if (awaiting[id]) {
            stale[id] = true;
            awaiting[id] = false;
        }
}

/* A confirm key: a ring fills over ConfirmMs while the finger stays, and only then is the press sent
 * (by animate_keys); lifting the finger or sliding off early sends nothing. */
static struct {
    lv_obj_t *ring = nullptr;
    int slot = -1;
    uint32_t started = 0;
    lv_indev_t *indev = nullptr;
} confirm;
/* Deleting the ring ends its animation */
void confirm_stop() {
    if (confirm.ring) lv_obj_delete(confirm.ring);
    confirm.ring = nullptr;
    confirm.slot = -1;
}
static void confirm_touch(lv_event_t *event) {
    const int slot = slot_of(event);
    if (!slot_used(slot)) return;
    confirm_stop();
    if (lv_event_get_code(event) != LV_EVENT_PRESSED || deck_model_locked()) return;
    auto *tile = page->keys[slot];
    const int size = LV_MIN(lv_obj_get_width(tile), lv_obj_get_height(tile)) - ks(28);
    confirm.ring = make_ring(tile, size, ks(8), Bg, Accent, 0);
    lv_obj_center(confirm.ring);
    confirm.slot = slot;
    confirm.started = millis();
    confirm.indev = lv_indev_active();
    lv_anim_t fill;
    lv_anim_init(&fill);
    lv_anim_set_var(&fill, confirm.ring);
    lv_anim_set_exec_cb(&fill, [](void *arc, int32_t value) { lv_arc_set_value(static_cast<lv_obj_t *>(arc), value); });
    lv_anim_set_values(&fill, 0, 100);
    lv_anim_set_duration(&fill, ConfirmMs);
    lv_anim_start(&fill);
}
static void confirm_tick() {
    if (confirm.slot < 0) return;
    if (deck_model_locked()) {
        confirm_stop();
        return;
    }
    /* LVGL keeps a pressed key pressed wherever the finger goes, so PRESS_LOST never comes: check the point here. */
    if (confirm.indev) {
        lv_point_t at;
        lv_indev_get_point(confirm.indev, &at);
        lv_area_t area;
        lv_obj_get_coords(page->keys[confirm.slot], &area);
        if (at.x < area.x1 || at.x > area.x2 || at.y < area.y1 || at.y > area.y2) {
            confirm_stop();
            return;
        }
    }
    if (millis() - confirm.started < ConfirmMs) return;
    const int slot = confirm.slot;
    confirm_stop();
    send_press(slot, false);
}

/* ---- Images ---- */
void image_frame(ImageTile &tile) {
    const auto &pixels = tile.image->frames[tile.frame];
    auto &to = tile.descriptor;
    to.header.magic = LV_IMAGE_HEADER_MAGIC;
    to.header.cf = LV_COLOR_FORMAT_RGB565A8;
    to.header.w = tile.image->width;
    to.header.h = tile.image->height;
    to.header.stride = tile.image->width * 2;
    to.data = pixels.data();
    to.data_size = pixels.size();
    lv_image_cache_drop(&to);
    lv_image_set_src(tile.widget, &to);
    lv_obj_invalidate(tile.widget);
    tile.due = millis() + tile.image->durations[tile.frame];
}
static void place_image(int slot, const std::shared_ptr<const DeckImage> &image, int cx, int cy) {
    auto &tile = page->images[slot];
    tile.image = image;
    tile.widget = lv_image_create(page->keys[slot]);
    lv_obj_set_pos(tile.widget, cx - image->width / 2, cy - image->height / 2);
    image_frame(tile);
}
static bool is_image(const char *icon) { return !strncmp(icon, "im:", 3); }
/* The host may believe the panel still has it (the cache dropped it): ask for it again, once per layout and minute.
 * Each rebuild while images stream in would ask again and crowd out touches. */
static void ask_image(const char *icon) {
    EXT_RAM_BSS_ATTR static char asked[DECK_MAX_BUTTONS][64];
    static uint32_t layout = 0, since = 0;
    if (layout != deck_model_buttons_version() || millis() - since > AskAgainMs) {
        memset(asked, 0, sizeof(asked));
        layout = deck_model_buttons_version();
        since = millis();
    }
    for (auto &entry : asked) {
        if (!strncmp(entry, icon, sizeof(entry) - 1)) return;
        if (entry[0]) continue;
        snprintf(entry, sizeof(entry), "%s", icon);
        send("{\"type\":\"image\",\"id\":\"%.60s\"}", icon);
        return;
    }
}
/* An image that arrives for a key on show goes into that key alone. A rebuild of the grid for it redrew every key,
 * once per image, and dropped a touch in progress. */
static void fill_images() {
    keys_shown.images = deck_image_generation();
    keys_shown.image_missing = false;
    for (int slot = 0; slot < DECK_MAX_BUTTONS; ++slot) {
        auto &wait = page->image_wait[slot];
        if (!wait.icon[0] || !page->keys[slot]) continue;
        auto image = deck_image_get(wait.icon);
        if (!image) {
            keys_shown.image_missing = true;
            continue;
        }
        wait.icon[0] = '\0';
        if (page->glyph_label[slot]) {
            lv_obj_delete(page->glyph_label[slot]);
            page->glyph_label[slot] = nullptr;
        }
        page->fast[slot][0] = FastLabel{};
        place_image(slot, image, wait.cx, wait.cy);
        lv_obj_move_to_index(page->images[slot].widget, 0); /* under the title and marks, where create_key puts it */
        keys_changed();
    }
}

/* ---- One key ---- */
/* A title takes one line, or two when it is wider than the key and has a space to break at; a longer one ends in dots
 * on the second line. A single long word stays on one line and ends in dots, instead of breaking mid-word. */
static int title_lines(const char *text, const lv_font_t *font, int width) {
    if (!strchr(text, ' ')) return 1;
    for (const char *word = text;
         *word;) { /* a word wider than the key would break inside it: one line with dots instead */
        const size_t length = strcspn(word, " ");
        char one[DECK_BUTTON_LABEL_MAX + 1];
        snprintf(one, sizeof(one), "%.*s", static_cast<int>(LV_MIN(length, sizeof(one) - 1)), word);
        if (text_size(one, font).x > width) return 1;
        word += length;
        while (*word == ' ') ++word;
    }
    lv_point_t size;
    lv_text_get_size(&size, text, font, 0, 0, width, LV_TEXT_FLAG_NONE);
    return size.y > lv_font_get_line_height(font) ? 2 : 1;
}
/* Where a key's title goes for its position and line count, and where its icon is centred. */
struct TitleBox {
    int y, h, icon_y;
};
static TitleBox title_box(const deck_button_t &value, const lv_font_t *font, int lines, int key_h) {
    const int h = lines * lv_font_get_line_height(font), edge = ks(14), bottom = key_h - h - edge;
    switch (value.title_position) {
        case TitleTop: return {edge, h, (edge + h + key_h) / 2};  /* the icon in the space below */
        case TitleMiddle: return {(key_h - h) / 2, h, key_h / 2}; /* over the icon */
        case TitleHidden: return {bottom, h, key_h / 2};
        default: return {bottom, h, bottom / 2 + ks(6)};
    }
}
/* Sets a one-slot key's title and returns where its icon is centred. */
static int set_title(lv_obj_t *name, const deck_button_t &value, int key_w, int key_h) {
    char mapped[DECK_BUTTON_LABEL_MAX * 2 + 4];
    const char *shown = map_check_glyph(value.label, mapped, sizeof(mapped));
    const lv_font_t *font = lv_obj_get_style_text_font(name, LV_PART_MAIN);
    const int room = key_w - 2 * ks(6),
              lines = value.title_position == TitleHidden ? 1 : title_lines(shown, font, room);
    const TitleBox at = title_box(value, font, lines, key_h);
    /* LONG_DOT wraps within the label's height: one line, or two that end in dots when even they are too short. */
    set_text(name, shown);
    lv_obj_set_pos(name, ks(6), at.y);
    lv_obj_set_size(name, room, at.h);
    return at.icon_y;
}
/* The ring's inside is about 80 px wide: longer values ("100%", "3.8GHz", "302rpm") step down a size, measured, instead
 * of touching the ring. */
static const lv_font_t *gauge_font(const char *text) {
    const int inside = ks(104) - 2 * ks(8) - ks(10);
    for (const lv_font_t *font : {&fq_font_dejavu_bold_28, &fq_font_dejavu_bold_24, &fq_font_dejavu_bold_20})
        if (text_size(text, kfit(font)).x <= inside) return kfit(font);
    return kfit(&fq_font_dejavu_16);
}
/* Sets a ring's value and its size, keeping the line centred where it was. */
void gauge_value(lv_obj_t *shown, const char *text) {
    const lv_font_t *font = gauge_font(text);
    int line = lv_font_get_line_height(font);
    int mid = lv_obj_get_style_y(shown, LV_PART_MAIN) + lv_obj_get_style_height(shown, LV_PART_MAIN) / 2;
    lv_label_set_text(shown, text);
    lv_obj_set_style_text_font(shown, font, 0);
    lv_obj_set_height(shown, line);
    lv_obj_set_y(shown, mid - line / 2);
}
static void sync_fast_key(int slot) {
    auto &icon = page->fast[slot][0], &title = page->fast[slot][1];
    auto look = [](FastLabel &item, lv_obj_t *shown) {
        item.obj = shown;
        item.draw = shown != nullptr;
        if (!shown) return;
        item.font = lv_obj_get_style_text_font(shown, LV_PART_MAIN);
        item.color = lv_obj_get_style_text_color(shown, LV_PART_MAIN);
    };
    look(icon, page->glyph_label[slot]);
    look(title, page->name_label[slot]);
    if (!title.obj) return;
    /* A title that is too long for its box is left to LVGL's dots. */
    const char *text = lv_label_get_text(title.obj);
    const int32_t w = lv_obj_get_style_width(title.obj, LV_PART_MAIN),
                  h = lv_obj_get_style_height(title.obj, LV_PART_MAIN);
    lv_point_t size;
    lv_text_get_size(&size, text, title.font, 0, 0, w, LV_TEXT_FLAG_NONE);
    title.draw = !lv_obj_is_hidden(title.obj) && text[0] && size.x <= w && size.y <= h;
}
static void fast_key_draw(lv_event_t *event) {
    /* A pressed key is transformed: LVGL draws it. */
    if (lv_event_get_code(event) == LV_EVENT_DRAW_MAIN &&
        lv_obj_has_state(lv_event_get_current_target_obj(event), LV_STATE_PRESSED))
        return;
    draw_labels(event, static_cast<FastLabel *>(lv_event_get_user_data(event)), nullptr, 2);
}
/* The last row of a 7 x 4 page stays put in a swipe: a shade apart from the page's own keys. */
constexpr int FixedRowFrom = 21;
static uint32_t default_tile(int slot) {
    return page->built_cols == 7 && page->built_rows == 4 && slot >= FixedRowFrom ? RailOn : Card;
}
static uint32_t tile_color(int slot, const deck_button_t &value) {
    return value.style & DECK_STYLE_BG ? value.bg : default_tile(slot);
}
static uint32_t ink(const deck_button_t &value) { return value.style & DECK_STYLE_TEXT ? value.text : Text; }

/* LVGL's symbols by the logical names a host may send instead of a Lucide one. */
static const char *fallback_icon(const char *name) {
    struct Entry {
        const char *name, *symbol;
    };
    static const Entry values[] = {
        {"ok", LV_SYMBOL_OK},           {"close", LV_SYMBOL_CLOSE},      {"settings", LV_SYMBOL_SETTINGS},
        {"home", LV_SYMBOL_HOME},       {"folder", LV_SYMBOL_DIRECTORY}, {"download", LV_SYMBOL_DOWNLOAD},
        {"refresh", LV_SYMBOL_REFRESH}, {"play", LV_SYMBOL_PLAY},        {"pause", LV_SYMBOL_PAUSE},
        {"stop", LV_SYMBOL_STOP},       {"plus", LV_SYMBOL_PLUS},        {"minus", LV_SYMBOL_MINUS},
        {"loop", LV_SYMBOL_LOOP},       {"list", LV_SYMBOL_LIST},        {"upload", LV_SYMBOL_UPLOAD},
        {"bolt", LV_SYMBOL_CHARGE},     {"bell", LV_SYMBOL_BELL},        {"wifi", LV_SYMBOL_WIFI},
        {"trash", LV_SYMBOL_TRASH},     {"edit", LV_SYMBOL_EDIT}};
    for (const auto &item : values)
        if (!strcmp(name, item.name)) return item.symbol;
    return nullptr;
}
/* The key's ring, picture, icon or symbol, centred on (cx, cy). */
static void create_icon(int slot, const deck_button_t &value, bool wide, int cx, int cy, int key_w, int key_h) {
    auto *tile = page->keys[slot];
    const int ring = ks(104);
    auto image = deck_image_get(value.icon);
    if (!image && is_image(value.icon)) {
        keys_shown.image_missing = true;
        ask_image(value.icon);
    }
    if (wide && value.ring && value.has_progress) {
        /* A ring (a timer) on the left, the time big to its right. */
        page->ring_arc[slot] = make_ring(tile, ring, ks(10), Bg, value.color, value.progress);
        lv_obj_set_pos(page->ring_arc[slot], ks(14), (key_h - ring) / 2);
        return;
    }
    if (value.has_gauge) {
        /* A ring filled to the percentage with the value inside; the badge says what is measured. */
        page->ring_arc[slot] = make_ring(tile, ring, ks(8), Bg, value.color, value.gauge_percent);
        lv_obj_set_pos(page->ring_arc[slot], cx - ring / 2, cy - ring / 2);
        page->gauge[slot] = true;
        page->value_label[slot] = centered(
            label(tile, value.gauge_text, cx - key_w / 2, cy - 18, key_w, kfit(&fq_font_dejavu_bold_28), value.color));
        gauge_value(page->value_label[slot], value.gauge_text);
        if (value.gauge_badge[0]) glyph(tile, value.gauge_badge, ks(18), ks(18), ks(20), Muted);
        return;
    }
    if (image) {
        place_image(slot, image, cx, cy);
        return;
    }
    auto *&shown = page->glyph_label[slot];
    shown = glyph(tile, value.icon, cx, cy, key_icon_px(), value.color);
    if (!shown) {
        if (const char *symbol = fallback_icon(value.icon))
            shown = centered(label(tile, symbol, 0, cy - 26, key_w, &lv_font_montserrat_48, value.color));
        else
            shown = glyph(tile, "lc:e426", cx, cy, key_icon_px(),
                          value.color); /* an app window: neutral, never a check mark */
    }
    if (is_image(value.icon)) {
        auto &wait = page->image_wait[slot];
        snprintf(wait.icon, sizeof(wait.icon), "%s", value.icon);
        wait.cx = cx;
        wait.cy = cy;
    }
}
/* A wide key: the title and a second line to the right of the icon, a progress bar underneath. */
static void create_wide_text(int slot, const deck_button_t &value, int width, int key_h) {
    auto *tile = page->keys[slot];
    const bool ring = value.ring;
    const int left = ring ? ks(130) : ks(112), room = width - left - ks(14);
    page->name_label[slot] = label(tile, value.label, left, ring ? ks(40) : ks(30), room,
                                   kfit(ring ? &fq_font_dejavu_bold_28 : &fq_font_dejavu_bold_24), ink(value));
    page->sub_label[slot] = label(tile, value.sub, left, ring ? ks(82) : ks(70), room, kfit(&fq_font_dejavu_20), Muted);
    if (!value.has_progress || ring) return;
    page->bar_width[slot] = room;
    auto *track = box(tile, left, key_h - ks(38), room, ks(6), 3, Bg);
    page->bar_fill[slot] = box(track, 0, 0, room * value.progress / 100, ks(6), 3, value.color);
}
/* Small marks in the corner say what else a key does: a ring for a long press, two dots for a double tap. */
static void create_marks(lv_obj_t *tile, const deck_button_t &value, int width) {
    int right = width - ks(12);
    if (value.has_double)
        for (int dot = 0; dot < 2; ++dot) {
            box(tile, right - ks(8), ks(12), ks(8), ks(8), ks(4), Muted);
            right -= ks(13);
        }
    if (!value.has_hold) return;
    auto *ring = box(tile, right - ks(14), ks(9), ks(14), ks(14), ks(7), Card);
    lv_obj_set_style_bg_opa(ring, LV_OPA_TRANSP, 0);
    border(ring, 2, Muted);
}
/* One key, built from nothing. */
static void create_key(int slot, const deck_button_t &value, int cols, int key_w, int key_h) {
    const int cells = value.span < 2 ? 1 : LV_MIN(static_cast<int>(value.span), cols - slot % cols),
              width = cells * key_w + (cells - 1) * KeyGap;
    const bool wide = cells > 1;
    page->base_bg[slot] = tile_color(slot, value);
    page->ids[slot] = value.id;
    auto *tile = page->keys[slot] =
        button(page->area, (slot % cols) * (key_w + KeyGap), (slot / cols) * (key_h + KeyGap), width, key_h, ks(20),
               page->base_bg[slot], nullptr);
    if (value.style & DECK_STYLE_BORDER) border(tile, 2, value.border);
    lv_obj_add_style(tile, &key_down_style, LV_STATE_PRESSED);
    if (wide) {
        create_icon(slot, value, true, ks(58), key_h / 2 - ks(12), key_w, key_h);
        create_wide_text(slot, value, width, key_h);
    } else {
        /* The title, one line or two, and the icon centred in the room it leaves. */
        const lv_font_t *font = title_font(value);
        const int lines = value.title_position == TitleHidden ? 1 : title_lines(value.label, font, key_w - 2 * ks(6));
        create_icon(slot, value, false, key_w / 2, title_box(value, font, lines, key_h).icon_y, key_w, key_h);
        auto *name = page->name_label[slot] = centered(label(tile, value.label, 0, 0, key_w, font, ink(value)));
        set_title(name, value, key_w, key_h);
        lv_obj_set_hidden(name, value.title_position == TitleHidden);
        if (!page->images[slot].widget && !page->ring_arc[slot]) {
            sync_fast_key(slot);
            for (auto code : {LV_EVENT_DRAW_MAIN, LV_EVENT_DRAW_POST_END})
                lv_obj_add_event_cb(tile, fast_key_draw, code, page->fast[slot]);
        }
    }
    create_marks(tile, value, width);
    if (value.confirm) {
        on(tile, {LV_EVENT_PRESSED, LV_EVENT_RELEASED, LV_EVENT_PRESS_LOST}, confirm_touch, slot);
        return;
    }
    /* With a hold action, a click is a short press only; a long press reports a hold instead. */
    if (value.has_hold)
        on(tile, {LV_EVENT_SHORT_CLICKED, LV_EVENT_LONG_PRESSED}, press, slot);
    else
        on(tile, {LV_EVENT_CLICKED}, press, slot);
}
/* A plain key (one slot, a Lucide icon, no gauge or bar) of the same shape as the one at its slot takes the new
 * page's label, icon and colors in place: no widgets are made or deleted, which costs more than drawing them. */
static bool plain_key(const deck_button_t &value) {
    char packed[5]{};
    return value.span < 2 && !value.has_gauge && !value.has_progress && !value.ring &&
           deck_lucide_glyph(value.icon, packed);
}
static bool same_shape(const deck_button_t &a, const deck_button_t &b) {
    return a.title_size == b.title_size && a.title_position == b.title_position && a.title_bold == b.title_bold &&
           a.has_hold == b.has_hold && a.has_double == b.has_double && a.confirm == b.confirm &&
           ((a.style ^ b.style) & DECK_STYLE_BORDER) == 0;
}
static void restyle_key(int slot, const deck_button_t &value) {
    auto *tile = page->keys[slot], *icon = page->glyph_label[slot], *name = page->name_label[slot];
    page->ids[slot] = value.id;
    end_flash(slot);
    page->base_bg[slot] = tile_color(slot, value);
    set_bg(tile, page->base_bg[slot]);
    if (value.style & DECK_STYLE_BORDER) set_color(tile, LV_STYLE_BORDER_COLOR, value.border);
    char packed[5]{};
    deck_lucide_glyph(value.icon, packed);
    set_text(icon, packed);
    set_text_color(icon, value.color);
    const int icon_y = set_title(name, value, page->built_key_w, page->built_key_h);
    lv_obj_set_y(icon, icon_y - lv_font_get_line_height(lv_obj_get_style_text_font(icon, LV_PART_MAIN)) /
                                    2); /* two lines lift it */
    set_text_color(name, ink(value));
    sync_fast_key(slot);
}
static void drop_key(int slot) {
    if (page->keys[slot]) lv_obj_delete(page->keys[slot]); /* its animations and a confirm ring go with it */
    if (page->blank[slot]) lv_obj_delete(page->blank[slot]);
    if (!building_ahead && confirm.slot == slot) {
        confirm.ring = nullptr;
        confirm.slot = -1;
    }
    lv_image_cache_drop(&page->images[slot].descriptor);
    page->images[slot] = ImageTile{};
    for (auto *widgets : {page->keys, page->blank, page->name_label, page->glyph_label, page->value_label,
                          page->sub_label, page->bar_fill, page->ring_arc})
        widgets[slot] = nullptr;
    page->fast[slot][0] = page->fast[slot][1] = FastLabel{};
    page->image_wait[slot] = ImageWait{};
    page->gauge[slot] = page->shown_plain[slot] = false;
    page->ids[slot] = page->bar_width[slot] = 0;
    page->flash_until[slot] = 0;
}

/* ---- A page ---- */
static bool key_pressed() {
    for (auto *tile : page->keys)
        if (tile && lv_obj_has_state(tile, LV_STATE_PRESSED)) return true;
    return false;
}
/* Builds *page from `list`: the page on the glass, or a page kept ahead (`page` pointed at it for the while). */
void build_page(const deck_button_t *list, int count) {
    const deck_grid_t grid = deck_model_grid();
    const int cols = grid.cols, rows = grid.rows, slots = cols * rows;
    const int key_w = (ContentW - (cols - 1) * KeyGap) / cols, key_h = (BodyH - (rows - 1) * KeyGap) / rows;
    /* Keys are drawn for 138 x 160. 7 x 4 keys (147 x 165) are about that size; 6 x 3 keys are a quarter larger and get
     * the larger type, 8 x 4 keys a little smaller. Titles go one size up on 7 x 4 too (16 px is under 3 mm). */
    key_scale.factor = LV_MIN(key_w / 138.f, key_h / 160.f);
    key_scale.large = key_scale.factor > 1.1f;
    key_scale.title_up = key_scale.factor > .97f;
    page->built_key_w = key_w;
    page->built_key_h = key_h;
    /* Another grid, or a finger on a key: everything new. A key kept under a finger would take the release as a
     * click on the new page's key. */
    if (cols != page->built_cols || rows != page->built_rows || key_pressed()) {
        lv_obj_clean(page->area);
        for (int slot = 0; slot < DECK_MAX_BUTTONS; ++slot) {
            page->keys[slot] = page->blank[slot] = nullptr;
            drop_key(slot);
        }
        page->built_cols = cols;
        page->built_rows = rows;
    }
    const deck_button_t *next[DECK_MAX_BUTTONS]{};
    bool covered[DECK_MAX_BUTTONS]{};
    for (int n = 0; n < count; ++n) {
        const int slot = list[n].id - 1;
        if (slot < 0 || slot >= slots) continue;
        next[slot] = &list[n];
        for (int extra = 1; extra < list[n].span && slot % cols + extra < cols; ++extra) covered[slot + extra] = true;
    }
    /* Out with what does not stay, before anything new is made. */
    for (int slot = 0; slot < DECK_MAX_BUTTONS; ++slot) {
        const bool keep_key = slot < slots && page->keys[slot] && next[slot] && page->shown_plain[slot] &&
                              plain_key(*next[slot]) && same_shape(page->shown_key[slot], *next[slot]);
        const bool keep_blank = slot < slots && page->blank[slot] && !next[slot] && !covered[slot];
        if (!keep_key && !keep_blank && (page->keys[slot] || page->blank[slot])) drop_key(slot);
    }
    for (int slot = 0; slot < slots; ++slot) {
        if (next[slot]) {
            const auto &value = *next[slot];
            if (page->keys[slot])
                restyle_key(slot, value);
            else {
                create_key(slot, value, cols, key_w, key_h);
                page->shown_plain[slot] = plain_key(value) && page->glyph_label[slot] && page->name_label[slot];
            }
            page->shown_key[slot] = value;
        } else if (!covered[slot] && !page->blank[slot]) {
            /* Empty slots stay as a faint outline, so the deck keeps its shape without looking like keys. */
            auto *empty = page->blank[slot] = box(page->area, (slot % cols) * (key_w + KeyGap),
                                                  (slot / cols) * (key_h + KeyGap), key_w, key_h, ks(20), Bg);
            lv_obj_set_style_bg_opa(empty, LV_OPA_TRANSP, 0);
            border(empty, 2, default_tile(slot) == RailOn ? 0x253947 : 0x121A1E);
        }
    }
}
void build_page_ahead(KeyPage *ahead, const deck_button_t *list, int count) {
    KeyPage *shown = page;
    const KeyScale scale = key_scale;
    const bool missing = keys_shown.image_missing;
    page = ahead;
    building_ahead = true;
    build_page(list, count);
    page = shown;
    building_ahead = false;
    key_scale = scale;
    keys_shown.image_missing = missing;
}
/* A new page replaces a few hundred widgets. Each one created, styled and placed would mark its area for redraw and
 * walk its parents to see whether it shows: the page is marked once instead, as a whole. */
static void build_shown_page() {
    lv_display_t *display = lv_obj_get_display(keys_area);
    lv_display_enable_invalidation(display, false);
    /* Versions read before the copy: a change that lands during it bumps them again and is drawn next tick. */
    const uint32_t buttons = deck_model_buttons_version(), live = deck_model_live_version();
    if (keys_shown.buttons != buttons) answers_stale();
    keys_shown.image_missing = false;
    keys_shown.images = deck_image_generation();
    confirm_stop(); /* a new page ends a confirm hold */
    EXT_RAM_BSS_ATTR static deck_button_t list[DECK_MAX_BUTTONS];
    int count = 0; /* static: 28 keys are too big for the LVGL task's stack */
    for (int n = 0; n < deck_model_button_count() && count < DECK_MAX_BUTTONS; ++n)
        if (deck_model_get_button(n, &list[count])) ++count;
    build_page(list, count);
    keys_shown.buttons = buttons;
    keys_shown.live = live;
    lv_display_enable_invalidation(display, true);
    lv_obj_invalidate(keys_area);
    keys_changed();
}
/* Labels, colors and gauge values change in place: a rebuild would drop a touch in progress. */
static void update_live() {
    const uint32_t version = deck_model_live_version(); /* before the copy, as in build_shown_page */
    for (int n = 0; n < deck_model_button_count(); ++n) {
        deck_button_t item{};
        if (!deck_model_get_button(n, &item) || item.id < 1 || item.id > DECK_MAX_BUTTONS || !page->keys[item.id - 1])
            continue;
        const int slot = item.id - 1;
        if (auto *value = page->value_label[slot]) {
            if (strcmp(lv_label_get_text(value), item.gauge_text)) gauge_value(value, item.gauge_text);
            set_text_color(value, item.color);
        }
        if (page->glyph_label[slot]) set_text_color(page->glyph_label[slot], item.color);
        set_text(page->name_label[slot], item.label);
        if (page->fast[slot][0].obj || page->fast[slot][1].obj) sync_fast_key(slot);
        set_text(page->sub_label[slot], item.sub);
        /* Color is not structural (deck_model same_structure), so the gauges recolor here too. */
        if (auto *fill = page->bar_fill[slot]) {
            lv_obj_set_width(fill, page->bar_width[slot] * item.progress / 100);
            set_bg(fill, item.color);
        }
        if (auto *arc = page->ring_arc[slot]) {
            lv_arc_set_value(arc, page->gauge[slot] ? item.gauge_percent : item.progress);
            set_color(arc, LV_STYLE_ARC_COLOR, item.color, LV_PART_INDICATOR);
        }
    }
    keys_shown.live = version;
    keys_changed();
}

/* ---- The header over the keys, the dots under them, and what lies over them ---- */
void send_nav(const char *what, int step) {
    if (can_send()) send("{\"type\":\"nav\",\"do\":\"%s\",\"step\":%d}", what, step);
}
void shake_dots(int step) { shake(header.dots, step); }
void shake_profile(int step) { shake(header.chip, step); }
void await_profile(int number) { toast_for = number; }
/* One dot per page of the profile, the current one lit, in the edge under the keys; none for a single page or in a
 * folder. */
static void update_dots(const deck_context_t &context) {
    constexpr int Most = 12;
    auto *dots = header.dots;
    const int count = context.pages > 1 && !context.can_go_back ? LV_MIN(context.pages, Most) : 0;
    lv_obj_set_hidden(dots, !count);
    if (!count) return;
    while (static_cast<int>(lv_obj_get_child_count(dots)) > count) lv_obj_delete(lv_obj_get_child(dots, -1));
    while (static_cast<int>(lv_obj_get_child_count(dots)) < count) box(dots, 0, 0, 10, 10, 5, Line);
    const int lit = LV_MIN(context.page_no, Most) - 1;
    for (int i = 0; i < count; ++i) set_bg(lv_obj_get_child(dots, i), i == lit ? Accent : Line);
}
/* The chip on the right of the keys' header: the profile while the PC answers, else that the PC is not connected. */
static void refresh_chip() {
    const bool linked = shows_linked();
    const char *text = linked ? profile_text : "PC offline";
    lv_obj_set_hidden(header.chip, !text[0]);
    set_text(header.chip_text, text);
    set_text_color(header.chip_text, linked ? Soft : Amber);
    set_bg(header.chip_dot, linked ? Accent : Amber);
}
static void update_context() {
    context_version = deck_model_context_version();
    const auto context = deck_model_context();
    char name[64], was[sizeof(profile_text)];
    snprintf(was, sizeof(was), "%s", profile_text);
    const bool arrived = toast_for && (toast_for < 0 || context.profile_no == toast_for);
    title_case(context.page, name, sizeof(name));
    title_case(context.profile, profile_text, sizeof(profile_text));
    set_text(header.title, name);
    lv_obj_set_hidden(header.back, !context.can_go_back);
    lv_obj_set_x(header.title,
                 Pad + (context.can_go_back ? BackW + 15 : 0)); /* the title moves over for the Back button */
    refresh_chip();
    update_dots(context);
    if (arrived && strcmp(was, profile_text)) {
        /* After a two-finger swipe the new profile's name shows over the keys for a second. */
        toast_for = 0;
        lv_label_set_text(header.toast_text, profile_text);
        lv_obj_set_hidden(header.toast, false);
        lv_obj_move_foreground(header.toast);
        toast_until = millis() + 1000;
        toast_shown = true;
    }
    refresh_rail();
}
/* Locked (a pill says how to unlock) or, less, without the PC, a veil in the background colour dims the keys: one
 * rectangle blended over them, where an opacity on keys_area would draw the whole key area into a layer on every
 * redraw. The veil takes no touches. */
static void dim_keys(lv_obj_t *, int32_t) {
    const bool locked = lv_subject_get_int(lock_subject) == 1;
    const lv_opa_t veil = locked ? LV_OPA_70 : shows_linked() ? LV_OPA_TRANSP : LV_OPA_40;
    lv_obj_set_hidden(header.veil, veil == LV_OPA_TRANSP);
    if (veil != LV_OPA_TRANSP && lv_obj_get_style_bg_opa(header.veil, LV_PART_MAIN) != veil)
        lv_obj_set_style_bg_opa(header.veil, veil, 0);
    lv_obj_set_hidden(header.lock_pill, !locked);
}
/* A Back button when there is a page to go back to, the page's name, and the profile as a chip on the right. */
static void build_header(lv_obj_t *view) {
    constexpr int ChipH = 43;
    const lv_font_t *title_font = &fq_font_dejavu_bold_34;
    header.back = back_button(view, [](lv_event_t *) { send_nav("back", -1); });
    lv_obj_set_hidden(header.back, true);
    header.title = label(view, "Main", Pad, head_text_y(title_font), ContentW / 2, title_font, Text);
    auto *chip = header.chip = box(view, 0, 0, LV_SIZE_CONTENT, ChipH, ChipH / 2, Card);
    lv_obj_set_flex_flow(chip, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(chip, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_hor(chip, 18, 0);
    lv_obj_set_style_pad_column(chip, 13, 0);
    header.chip_dot = box(chip, 0, 0, 11, 11, 6, Accent);
    header.chip_text = label(chip, "", 0, 0, LV_SIZE_CONTENT, &fq_font_dejavu_24, Soft);
    lv_obj_set_style_max_width(header.chip_text, ContentW / 2 - 50, 0);
    lv_obj_align(chip, LV_ALIGN_TOP_RIGHT, -Pad, HeadButtonY + (HeadButtonH - ChipH) / 2);
    lv_obj_bind_int(chip, link_subject, [](lv_obj_t *, int32_t) { refresh_chip(); });
}
static void build_over_keys(lv_obj_t *view) {
    constexpr int DotsY = H - Top + (Top - 10) / 2, PillW = 650, PillH = 80;
    header.veil = box(view, Pad, BodyY, ContentW, BodyH, 0, Bg);
    lv_obj_set_hidden(header.veil, true);
    header.dots = clear_box(view, 0, DotsY, LV_SIZE_CONTENT, 10);
    lv_obj_set_flex_flow(header.dots, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(header.dots, 13, 0);
    lv_obj_align(header.dots, LV_ALIGN_TOP_MID, 0, DotsY);
    lv_obj_set_hidden(header.dots, true);
    auto *toast = header.toast = box(view, 0, 0, LV_SIZE_CONTENT, PillH, PillH / 2, RailOn);
    lv_obj_set_style_pad_hor(toast, 45, 0);
    border(toast, 2, Accent);
    header.toast_text = label(toast, "", 0, 0, LV_SIZE_CONTENT, &fq_font_dejavu_bold_34, Text);
    lv_obj_set_style_max_width(header.toast_text, ContentW - 150, 0);
    lv_obj_center(header.toast_text);
    lv_obj_align(toast, LV_ALIGN_TOP_MID, 0, BodyY + (BodyH - PillH) / 2);
    lv_obj_set_hidden(toast, true);
    auto *lock = header.lock_pill =
        box(view, Pad + (ContentW - PillW) / 2, BodyY + (BodyH - PillH) / 2, PillW, PillH, PillH / 2, Card);
    border(lock, 2, Amber);
    lv_obj_set_flex_flow(lock, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(lock, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(lock, 15, 0);
    glyph(lock, "lc:e10b", 0, 0, 30, Amber);
    label(lock, "Locked: hold the lock to unlock", 0, 0, LV_SIZE_CONTENT, &fq_font_dejavu_24, Text);
    lv_obj_bind_int(lock, lock_subject, dim_keys);
    lv_obj_bind_int(keys_area, link_subject, dim_keys);
}
void build_keys_view() {
    auto *view = views[ViewKeys];
    build_header(view);
    keys_area = clear_box(view, Pad, BodyY, ContentW, BodyH);
    build_key_swipe();
    build_over_keys(view);
    bsp_display_cull_children(keys_area);
}
void sync_keys_view() {
    build_shown_page();
    update_context();
}

/* ---- Every tick ---- */
static void follow_model() {
    if (keys_shown.buttons != deck_model_buttons_version()) {
        build_shown_page();
        return;
    }
    /* Compare the insert generation, not the count: a full cache evicts one image per insert. */
    ahead_images_arrived();
    if (keys_shown.image_missing && deck_image_generation() != keys_shown.images) fill_images();
    if (keys_shown.live != deck_model_live_version()) update_live();
}
void update_keys() {
    if (!key_page_moving()) follow_model(); /* the keys under a swipe change when it lands */
    if (context_version != deck_model_context_version()) update_context();
    if (toast_shown && due(toast_until)) {
        toast_shown = false;
        lv_obj_set_hidden(header.toast, true);
    }
}
static void take_feedback() {
    int id = 0;
    deck_feedback_t result;
    while (deck_model_take_feedback(&id, &result)) {
        if (id < 1 || id > DECK_MAX_BUTTONS) continue;
        awaiting[id] = false;
        if (stale[id]) {
            stale[id] = false;
            continue;
        }
        for (int slot = 0; slot < DECK_MAX_BUTTONS; ++slot) {
            if (page->ids[slot] != id || !page->keys[slot]) continue;
            if (result == DECK_FEEDBACK_ALERT)
                flash(slot, AlertBg, AlertMs);
            else
                flash_done(slot);
        }
    }
}
void animate_keys() {
    const bool seen =
        view == ViewKeys && !drawer_open() && deck_model_screen() == DECK_SCREEN_DECK && !deck_model_dimmed();
    if (seen && !key_page_moving())
        for (auto &tile : page->images)
            if (tile.image && tile.image->frames.size() > 1 && due(tile.due)) {
                tile.frame = (tile.frame + 1) % tile.image->frames.size();
                image_frame(tile);
                keys_changed();
            }
    keep_pages_ahead(seen);
    take_feedback();
    for (int slot = 0; slot < DECK_MAX_BUTTONS; ++slot)
        if (page->flash_until[slot] && page->keys[slot] && due(page->flash_until[slot])) {
            end_flash(slot);
            lv_obj_set_style_bg_color(page->keys[slot], lv_color_hex(page->base_bg[slot]), 0);
            keys_changed();
        }
    confirm_tick();
}
} // namespace ui
