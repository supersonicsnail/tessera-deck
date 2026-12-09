/* The firmware's own configuration (esp/build/idf6/config/sdkconfig.h, made by `idf.py reconfigure`), so the virtual
 * panel runs with the exact values the board is built with. SIM_SDKCONFIG is its path, set by tests/sim/CMakeLists.txt.
 * Overrides for the virtual panel only follow it. */
#pragma once
#include SIM_SDKCONFIG
#ifdef SIM_ROTATION  /* a 90/270 build of the virtual panel without touching esp/sdkconfig */
#undef CONFIG_TESSERA_DISPLAY_ROTATION
#define CONFIG_TESSERA_DISPLAY_ROTATION SIM_ROTATION
#endif
