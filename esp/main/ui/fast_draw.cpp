#include "fast_draw.h"
#include "lvgl_private.h"
#include "screens.h"
#include <cstdio>

namespace ui {
void draw_labels(lv_event_t *event, FastLabel *labels, const FittedText *texts, int count) {
    if (lv_event_get_code(event) == LV_EVENT_DRAW_POST_END) {
        for (int i = 0; i < count; ++i)
            if (labels[i].hid && labels[i].obj) {
                labels[i].obj->hidden = 0;
                labels[i].hid = false;
            }
        return;
    }
    lv_obj_t *parent = lv_event_get_current_target_obj(event);
    lv_layer_t *layer = lv_event_get_layer(event);
    lv_area_t clip;
    if (!layer || layer->opa <= LV_OPA_MIN || !lv_area_intersect(&clip, &layer->_clip_area, &parent->coords)) return;
    const lv_area_t saved_clip = layer->_clip_area;
    layer->_clip_area = clip;
    lv_draw_label_dsc_t dsc;
    lv_draw_label_dsc_init(&dsc);
    dsc.text_local = 0;
    for (int i = 0; i < count; ++i) {
        auto &item = labels[i];
        if (!item.draw || !item.obj || item.obj->hidden) continue;
        if (lv_area_is_on(&clip, &item.obj->coords)) {
            dsc.align = item.align;
            dsc.color = item.color;
            dsc.font = item.font;
            dsc.text = texts ? texts[i] : lv_label_get_text(item.obj);
            lv_draw_label(layer, &dsc, &item.obj->coords);
        }
        item.obj->hidden = 1;
        item.hid = true;
    }
    layer->_clip_area = saved_clip;
}
bool fit_text(const char *txt, int32_t w, const lv_font_t *font, char *fitted, size_t size, const char *dots) {
    const int32_t h = lv_font_get_line_height(font);
    const size_t all = strlen(txt);
    lv_point_t sz = text_size(txt, font);
    if (sz.x <= w && all < size - 4) {
        snprintf(fitted, size, "%s", txt);
        return sz.y <= h;
    }
    auto cut = [&](size_t keep) {
        while (keep > 0 && (static_cast<uint8_t>(txt[keep]) & 0xC0) == 0x80) --keep; /* never half a character */
        while (keep > 0 && txt[keep - 1] == ' ') --keep;
        snprintf(fitted, size, "%.*s%s", static_cast<int>(keep), txt, dots);
        sz = text_size(fitted, font);
        return sz.x <= w;
    };
    size_t fits = 0,
           over = LV_MIN(all, size - 4) + 1; /* halved: measuring the text once a letter took too long for a frame */
    while (over - fits > 1) {
        const size_t middle = (fits + over) / 2;
        if (cut(middle))
            fits = middle;
        else
            over = middle;
    }
    cut(fits);
    return sz.x <= w && sz.y <= h;
}

static void mark_rows(lv_obj_t *area, uint32_t &rows, int most) {
    for (int r = 0; rows && most; ++r) {
        if (!(rows >> r & 1)) continue;
        --most;
        rows &= ~(1u << r);
        lv_area_t row;
        lv_obj_get_coords(lv_obj_get_child(area, r), &row);
        lv_obj_invalidate_area(area, &row);
    }
}
void ChangedRows::filled(lv_obj_t *area, uint32_t changed) {
    if (changed) lv_obj_update_layout(area);
    marks_on(area);
    rows |= changed;
    filled_now = changed != 0;
    if (!idle_running()) mark_rows(area, rows, 32);
}
void ChangedRows::scan(lv_obj_t *area) {
    if (!filled_now) mark_rows(area, rows, 2);
    filled_now = false;
}

#if UI_FAST_ROWS
bool fast_rows_skipped(lv_event_t *event, lv_obj_t *area, bool &skipped) {
    if (lv_event_get_code(event) != LV_EVENT_DRAW_POST_END) return false;
    if (skipped) {
        area->hidden = 0;
        skipped = false;
    }
    return true;
}
void draw_fast_rows(lv_event_t *event, const FastRows &list, bool &skipped) {
    const int top = list.area->coords.y1;
    if (lv_event_get_code(event) == LV_EVENT_COVER_CHECK) {
        if (lv_event_get_cover_area(event)->y1 >= top)
            static_cast<lv_cover_check_info_t *>(lv_event_get_param(event))->res = LV_COVER_RES_COVER;
        return;
    }
    auto *layer = lv_event_get_layer(event);
    const lv_area_t clip = layer->_clip_area;
    if (clip.y1 < top) return;
    const int first = (clip.y1 - top) / list.pitch, last = LV_MIN(list.count - 1, (clip.y2 - top) / list.pitch);
    bool ready = first <= last && clip.y2 < list.bottom && !list.area->hidden &&
                 lv_obj_get_style_opa(list.area, LV_PART_MAIN) == LV_OPA_COVER;
    for (int i = first; ready && i <= last; ++i) {
        const lv_obj_t *row = list.row(i);
        ready = row && !row->hidden && lv_obj_get_state(row) == LV_STATE_DEFAULT &&
                lv_obj_get_style_opa(row, LV_PART_MAIN) == LV_OPA_COVER;
    }
    if (ready) {
        for (int i = first; i <= last; ++i) {
            layer->_clip_area.y1 = LV_MAX(clip.y1, top + i * list.pitch);
            layer->_clip_area.y2 = i == last ? clip.y2 : top + (i + 1) * list.pitch - 1;
            if (!bsp_draw_text_row(layer, &list.layout[i], lv_color_hex(Bg))) {
                ready = false;
                break;
            }
            if (const lv_obj_t *ring = list.ring(i); ring && lv_area_is_on(&layer->_clip_area, &ring->coords)) {
                lv_draw_border_dsc_t line;
                lv_draw_border_dsc_init(&line);
                line.color = lv_obj_get_style_border_color(ring, LV_PART_MAIN);
                line.width = lv_obj_get_style_border_width(ring, LV_PART_MAIN);
                line.radius = lv_obj_get_style_radius(ring, LV_PART_MAIN);
                lv_draw_border(layer, &line, &ring->coords);
            }
        }
        layer->_clip_area = clip;
        if (ready) {
            list.area->hidden = 1;
            skipped = true;
            return;
        }
    }
    /* We claimed coverage, so supply the normal background before LVGL visits the children. */
    lv_draw_fill_dsc_t fill;
    lv_draw_fill_dsc_init(&fill);
    fill.color = lv_color_hex(Bg);
    lv_draw_fill(layer, &fill, &clip);
}
void add_fast_rows(lv_obj_t *view, lv_event_cb_t draw) {
    on(view, {LV_EVENT_COVER_CHECK, LV_EVENT_DRAW_MAIN, LV_EVENT_DRAW_POST_END}, draw);
}

/* Where a title is cut to fit, remembered: measured ahead for the other pages (measure_title). */
struct TitleFit {
    uint32_t hash;
    uint8_t length;
    bool dots, fits;
};
EXT_RAM_BSS_ATTR static TitleFit title_fits[64];
static bool fit_title(const char *title, int32_t w, const lv_font_t *font, char *out, size_t size) {
    Hash hash;
    hash.add(static_cast<uint32_t>(w));
    hash.add(static_cast<uint32_t>(reinterpret_cast<uintptr_t>(font)));
    hash.text(title);
    auto &known = title_fits[hash.value % 64];
    if (known.hash == hash.value) {
        snprintf(out, size, "%.*s%s", known.length, title, known.dots ? "..." : "");
        return known.fits;
    }
    const bool fits = fit_text(title, w, font, out, size, "..."), dots = strcmp(out, title) != 0;
    const size_t n = strlen(out) - (dots ? 3 : 0);
    known = {hash.value, static_cast<uint8_t>(LV_MIN(n, 255)), dots, fits};
    return fits;
}
void measure_title(const char *title, int32_t w, const lv_font_t *font) {
    char out[200];
    fit_title(title, w, font, out, sizeof(out));
}
/* A one-line label's glyphs, for draw_fast_rows; a hidden or empty one has none. False: LVGL must draw it. */
static bool label_run(lv_obj_t *obj, bsp_label_run_t &run, bool may_be_long) {
    run.count = 0;
    if (!obj || lv_obj_is_hidden(obj) || !lv_label_get_text(obj)[0]) return true;
    const int32_t w = lv_obj_get_style_width(obj, LV_PART_MAIN), h = lv_obj_get_style_height(obj, LV_PART_MAIN);
    FittedText fitted;
    lv_draw_label_dsc_t dsc;
    lv_draw_label_dsc_init(&dsc);
    dsc.font = lv_obj_get_style_text_font(obj, LV_PART_MAIN);
    dsc.color = lv_obj_get_style_text_color(obj, LV_PART_MAIN);
    dsc.align = lv_obj_get_style_text_align(obj, LV_PART_MAIN);
    dsc.text = lv_label_get_text(obj);
    if (may_be_long) {
        if (!fit_title(dsc.text, w, dsc.font, fitted, sizeof(fitted))) return false;
        dsc.text = fitted;
    }
    bsp_prepare_label_run(&run, &dsc, w, h);
    return run.count >= 0;
}
bool prepare_row(bsp_text_row_t &layout, const RowParts &parts) {
    layout.card = {};
    layout.card_color = lv_color_hex(Card);
    layout.radius = 20;
    layout.dot_radius = 0;
    for (auto &run : layout.labels) run.count = 0;
    for (int i = 0; i < 4; ++i)
        if (!label_run(parts.labels[i], layout.labels[i], i < parts.long_texts)) return false;
    return true;
}
/* Layout is stable for the whole refresh, including all tiles of a row. */
lv_obj_t *place_row(bsp_text_row_t &layout, const RowParts &parts) {
    if (!lv_area_is_equal(&layout.card, &parts.row->coords)) {
        layout.card = parts.row->coords;
        for (int i = 0; i < 4; ++i)
            if (layout.labels[i].count) layout.labels[i].box = parts.labels[i]->coords;
    }
    return parts.row;
}
#else
void measure_title(const char *, int32_t, const lv_font_t *) {}
#endif
} // namespace ui
