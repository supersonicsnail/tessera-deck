#pragma once

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

void ui_init(void);
/* Plays the boot screen over the deck, then shows the keys; call once, after ui_init. */
void ui_boot_start(void);
/* The firmware version the about sheet shows; call before ui_init. */
void ui_set_firmware_version(const char *version);
/* The most fingers down during the touch (the board's touch driver); without it every swipe counts as one finger. */
void ui_set_finger_source(int (*peak)(void), int (*now)(void));
/* Shows a screen, by its place in ui::View (screens.h); used by the tests. */
void ui_show_view(int index);
/* Drops cached pre-turned pictures when the display rotation flips live (90 <-> 270). Caller holds the display lock. */
void ui_rotation_changed(void);

/* Read-only USB diagnostics: writes a JSON-ish summary of the current
 * screen and its main labels. Caller must hold the LVGL display lock.
 * Returns 0 on success, negative on truncation/being busy. */
int ui_debug_visible_text(char *out, size_t out_size);

#ifdef __cplusplus
}
#endif
