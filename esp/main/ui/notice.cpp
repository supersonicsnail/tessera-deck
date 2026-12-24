/* A short message from the host (AD_NOTIFY) on the top layer, over whichever screen shows. Only the banner takes
 * touches, and a tap on it closes it. A new message replaces the one on show; one that arrives while the boot screen
 * plays waits for it to end. */
#include "screens.h"

namespace ui {
constexpr uint32_t Colors[] = {Cyan, Accent, Amber, Red}; /* info, ok, warn, error */
static struct {
    lv_obj_t *banner = nullptr;
    uint32_t until = 0;
} notice;

void close_notice() {
    if (notice.banner) lv_obj_delete(notice.banner);
    notice.banner = nullptr;
}
/* Deleted a little later: not inside its own event */
static void tapped(lv_event_t *) {
    if (notice.banner) lv_obj_delete_async(notice.banner);
    notice.banner = nullptr;
}
static void show_notice(const char *text, int level, int seconds) {
    close_notice();
    /* InsetY: above and below the text, so one line stays over the header (back, title and chip) and leaves the keys
     * clear. */
    constexpr int InsetY = 18, InsetX = 23, Border = 2, Mark = 8, TextX = InsetX + Mark + 20,
                  TextW = ContentW - 2 * Border - TextX - InsetX;
    auto *banner = notice.banner = box(lv_layer_top(), Rail + Pad, 0, ContentW, 0, 20, Card);
    lv_obj_set_clickable(banner, true);
    border(banner, Border, Line);
    /* The text is the host's: set as it is, never formatted. One or two lines; a longer one ends in dots. */
    const int text_h = wrap_label(label(banner, text, TextX, InsetY, TextW, &fq_font_dejavu_30, Text), 2),
              height = text_h + 2 * InsetY + 2 * Border;
    lv_obj_set_height(banner, height);
    lv_obj_set_y(banner, LV_MAX(5, (BodyY - height) / 2));
    lv_obj_set_style_shadow_width(banner, 30, 0);
    lv_obj_set_style_shadow_color(banner, lv_color_hex(0x000000), 0);
    lv_obj_set_style_shadow_opa(banner, LV_OPA_60, 0);
    box(banner, InsetX, InsetY, Mark, text_h, Mark / 2,
        Colors[level >= 0 && level < 4 ? level : 0]); /* the level's colored edge */
    on(banner, {LV_EVENT_CLICKED}, tapped);
    notice.until = millis() + static_cast<uint32_t>(seconds) * 1000;
}
void update_notice() {
    if (notice.banner && due(notice.until)) close_notice();
    char text[DECK_NOTICE_MAX + 1];
    int level = 0, seconds = 0;
    if (booting() || !deck_model_take_notice(text, sizeof(text), &level, &seconds)) return;
    record_event(text);
    if (!quiet && !drawer_open()) show_notice(text, level, seconds);
}
} // namespace ui
