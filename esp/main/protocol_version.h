#pragma once
/* Version of the USB line protocol the firmware speaks; reported by get_info and checked by the host.
 * 1 = original firmware, 2 = adds the protocol field and long-press (hold) events,
 * 3 = adds per-key colors (bg, text_color, border), the ambient clock screen and the offline layout,
 * 4 = adds the cockpit screens. Later additions are capability fields in get_info, not new versions:
 * "reset" (why the panel last started), "ota":1 (AD_OTA_* over-USB update), "layoutSaved",
 * "imgAck":1 (AD_IMG_BEGIN takes "ack" and the panel then acknowledges image data) and "notify":1 (AD_NOTIFY banners). */
#define TESSERA_PROTOCOL 4
/* 5 = the key grid (docs/GRID.md): cols, rows and grids in get_info, AD_GRID and the layout's "grid". Only a board that
 * offers a grid other than 6 x 3 reports it; every other board stays on 4. */
#define TESSERA_PROTOCOL_GRID 5
