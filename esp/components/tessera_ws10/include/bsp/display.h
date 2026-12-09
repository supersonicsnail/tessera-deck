/*
 * Tessera board support: Waveshare ESP32-P4-WIFI6-DB + Waveshare 10.1-DSI-TOUCH-A (docs/WS10.md).
 * The panel is 800 x 1280 portrait; Tessera runs it as 1280 x 800 landscape.
 */
#pragma once

/* The panel as it scans out. */
#define BSP_LCD_H_RES   (800)
#define BSP_LCD_V_RES   (1280)
/* The screen as the UI sees it, turned to landscape (CONFIG_TESSERA_DISPLAY_ROTATION, 90 or 270). */
#define BSP_SCREEN_W    (1280)
#define BSP_SCREEN_H    (800)
