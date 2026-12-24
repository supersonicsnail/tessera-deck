/* Text drawn straight from its parent instead of by a walk over the label widgets, which stay in the tree for input,
 * layout and the tests. */
#pragma once
#include "widgets.h"
#if __has_include("bsp/label_run.h")
#include "bsp/label_run.h"
#define UI_FAST_ROWS 1 /* the board draws whole rows; without it (the native tests) LVGL draws them */
#else
#define UI_FAST_ROWS 0
#endif

namespace ui {
/* A label its parent draws: it is hidden for the children loop (draw_labels) and shown again after it. */
struct FastLabel {
    lv_obj_t *obj = nullptr;
    const lv_font_t *font = nullptr;
    lv_color_t color{};
    lv_text_align_t align = LV_TEXT_ALIGN_CENTER;
    bool draw = false, hid = false;
};
/* `texts` may be null: the labels' own text. For LV_EVENT_DRAW_MAIN and LV_EVENT_DRAW_POST_END. */
using FittedText = char[200];
void draw_labels(lv_event_t *event, FastLabel *labels, const FittedText *texts, int count);
/* Text as drawn on one line `w` wide: wider than that, it is cut here, once, to whole characters and `dots`; the fast
 * draw then covers long titles too, instead of LVGL's dot mode laying the label out on every frame. False when it does
 * not fit even so. */
bool fit_text(const char *text, int32_t w, const lv_font_t *font, char *fitted, size_t size, const char *dots);

/* The rows of a list (the area's first children) that were filled anew. Filling a page takes most of a scan and so does
 * drawing it. So the rows are marked at the scans after (idle_work), two a scan, from the top: a page is whole within
 * 70 ms, and a frame still fits when the PC sends something meanwhile. Each is marked once, whole: its parts marking
 * themselves came to more areas than LVGL keeps on a turned page, and it then drew the entire screen, rail and all. */
struct ChangedRows {
    uint32_t rows = 0;
    bool filled_now = false;                       /* by the touch this very scan was read for */
    void filled(lv_obj_t *area, uint32_t changed); /* ends what marks_off(area) began */
    void scan(lv_obj_t *area);
};

#if UI_FAST_ROWS
/* A list of rows of the same height. Tiles can span several rows: the widget walk is replaced only if every visible row
 * can be drawn directly, leaving the widgets in place for input and non-standard states. */
struct FastRows {
    lv_obj_t *area;           /* holds the rows, `pitch` apart from its top */
    int count, pitch, bottom; /* `bottom`: from here on (screen y) something else is drawn */
    bsp_text_row_t *layout;
    lv_obj_t *(*row)(int i);  /* its widget, up to date in `layout`; none when it must be drawn by LVGL */
    lv_obj_t *(*ring)(int i); /* the widget whose border goes over the row, or none */
};
bool fast_rows_skipped(lv_event_t *event, lv_obj_t *area, bool &skipped);
void draw_fast_rows(lv_event_t *event, const FastRows &list, bool &skipped);
void add_fast_rows(lv_obj_t *view, lv_event_cb_t draw);

/* A row made of a card and up to four labels. The first `long_texts` may be too wide for their label. */
struct RowParts {
    lv_obj_t *row;
    lv_obj_t *labels[4];
    int long_texts;
};
bool prepare_row(bsp_text_row_t &layout, const RowParts &parts); /* false: LVGL must draw it */
lv_obj_t *place_row(bsp_text_row_t &layout, const RowParts &parts);
#endif
/* Measures where a title is cut ahead of the page that shows it. */
void measure_title(const char *title, int32_t w, const lv_font_t *font);
} // namespace ui
