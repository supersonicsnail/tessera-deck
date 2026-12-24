/* The keys, between building a page (keys.cpp) and swiping between pages (key_swipe.cpp). */
#pragma once
#include "deck_images.h"
#include "fast_draw.h"
#include "screens.h"
#include <memory>

namespace ui {
struct ImageTile {
    std::shared_ptr<const DeckImage> image;
    lv_obj_t *widget = nullptr;
    lv_image_dsc_t descriptor{};
    uint32_t due = 0;
    size_t frame = 0;
};
/* Where an image the host has not sent yet goes */
struct ImageWait {
    char icon[DECK_ICON_NAME_MAX + 1];
    int cx, cy;
};
/* One page of keys and everything known about each slot (id - 1). The page on the glass is *page; the pages either side
 * of it can be built ahead, off the glass, so a swipe shows them at once (key_swipe.cpp). */
struct KeyPage {
    lv_obj_t *area = nullptr; /* the keys' parent: inside keys_area while shown, else on a screen that never shows */
    lv_obj_t *keys[DECK_MAX_BUTTONS]{}, *name_label[DECK_MAX_BUTTONS]{}, *glyph_label[DECK_MAX_BUTTONS]{},
        *value_label[DECK_MAX_BUTTONS]{};
    lv_obj_t *sub_label[DECK_MAX_BUTTONS]{}, *bar_fill[DECK_MAX_BUTTONS]{}, *ring_arc[DECK_MAX_BUTTONS]{};
    FastLabel fast[DECK_MAX_BUTTONS]
                  [2]{};            /* a one-slot key's icon and title: 56 fewer widget walks per redraw of 28 keys */
    bool gauge[DECK_MAX_BUTTONS]{}; /* ring_arc shows gauge_percent, not progress */
    int bar_width[DECK_MAX_BUTTONS]{};
    int ids[DECK_MAX_BUTTONS]{};
    uint32_t flash_until[DECK_MAX_BUTTONS]{}, base_bg[DECK_MAX_BUTTONS]{};
    ImageTile images[DECK_MAX_BUTTONS];
    ImageWait image_wait[DECK_MAX_BUTTONS]{};
    /* What each slot shows, for building the next page in place (build_keys_now). */
    deck_button_t shown_key[DECK_MAX_BUTTONS]{};
    bool shown_plain[DECK_MAX_BUTTONS]{};
    lv_obj_t *blank[DECK_MAX_BUTTONS]{}; /* the faint tile of an empty slot */
    int built_cols = 0, built_rows = 0, built_key_w = 0, built_key_h = 0;
};
extern KeyPage key_pages[3], *page;
extern lv_obj_t *keys_area;
constexpr int KeyGap = 15;

/* The size of the keys being built, and the versions of the model the page on the glass shows. */
struct KeyScale {
    float factor = 1;
    bool large = false, title_up = false;
};
extern KeyScale key_scale;
struct KeysShown {
    uint32_t buttons = 0, live = 0, images = 0;
    bool image_missing = false;
};
extern KeysShown keys_shown;

void build_page(const deck_button_t *list, int count);
void build_page_ahead(KeyPage *ahead, const deck_button_t *list, int count);
void image_frame(ImageTile &tile);
/* Answers still awaited belong to the page that goes: they must not light its successor's keys. */
void answers_stale();
void send_nav(const char *what, int step);
void shake_dots(int step);
void shake_profile(int step);
void await_profile(int number); /* its name shows when the host gets there; -1: the host gave no number */

void build_key_swipe();
void keys_changed(); /* the picture of the page on the glass is old */
void keep_pages_ahead(bool keys_seen);
void ahead_images_arrived();
} // namespace ui
