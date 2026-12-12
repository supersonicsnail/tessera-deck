# The virtual panel: the firmware's app (esp/main) and board code (esp/components/tessera_ws10), built for a PC
# against the stand-ins in tests/sim/include. See docs/TESTING.md.
#
#   cmake -S tests/sim -B build/sim -G Ninja && cmake --build build/sim
#   cmake -S tests/sim -B build/sim-asan -G Ninja -DSIM_SANITIZE=ON   (AddressSanitizer + UndefinedBehaviorSanitizer)
#
# It needs esp/build/idf6/config/sdkconfig.h and esp/managed_components, which `idf.py -B build/idf6 reconfigure`
# (or any firmware build) makes. The source list is read from esp/main/CMakeLists.txt, so a file the firmware adds
# is built here too.
cmake_minimum_required(VERSION 3.20)
project(tessera_virtual_panel LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_C_STANDARD 11)
get_filename_component(ESP "${CMAKE_CURRENT_SOURCE_DIR}/../../esp" ABSOLUTE)
set(LVGL "${ESP}/managed_components/lvgl__lvgl")
set(CJSON "${ESP}/managed_components/espressif__cjson/cJSON")
set(SIM_SDKCONFIG "${ESP}/build/idf6/config/sdkconfig.h" CACHE FILEPATH "The firmware's generated sdkconfig.h")
option(SIM_SANITIZE "Build with AddressSanitizer and UndefinedBehaviorSanitizer" OFF)
set(SIM_ROTATION "" CACHE STRING "Override CONFIG_TESSERA_DISPLAY_ROTATION (90 or 270)")

foreach(needed "${SIM_SDKCONFIG}" "${LVGL}/src" "${CJSON}/cJSON.c")
  if(NOT EXISTS "${needed}")
    message(FATAL_ERROR "${needed} is missing. Run `idf.py -B build/idf6 reconfigure` in esp/ first (the dev script's `sim-build` does).")
  endif()
endforeach()

file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/../../VERSION" FW_VERSION LIMIT_COUNT 1)
file(STRINGS "${SIM_SDKCONFIG}" CJSON_LIMIT_LINE REGEX "^#define CONFIG_CJSON_NESTING_LIMIT ")
string(REGEX REPLACE "^#define CONFIG_CJSON_NESTING_LIMIT " "" CJSON_LIMIT "${CJSON_LIMIT_LINE}")

# The firmware's sources, as esp/main/CMakeLists.txt lists them.
file(READ "${ESP}/main/CMakeLists.txt" MAIN_CMAKE)
string(REGEX MATCHALL "\"[A-Za-z0-9_/.-]+\\.(c|cpp)\"" MAIN_QUOTED "${MAIN_CMAKE}")
set(APP_SOURCES "")
foreach(q ${MAIN_QUOTED})
  string(REPLACE "\"" "" f "${q}")
  list(APPEND APP_SOURCES "${ESP}/main/${f}")
endforeach()
# The C5's Wi-Fi needs the chip: sim_wifi.cpp stands in for it (the link code itself is the firmware's own).
list(FILTER APP_SOURCES EXCLUDE REGEX "/wifi_service\\.c$")
list(APPEND APP_SOURCES "${ESP}/components/tessera_ws10/tessera_ws10.c" "${ESP}/components/tessera_ws10/frame_pipe.c"
  "${ESP}/components/tessera_ws10/turned_draw.c"
  "${CJSON}/cJSON.c")

set(SIM_INCLUDES "${CMAKE_CURRENT_SOURCE_DIR}/include" "${CMAKE_CURRENT_SOURCE_DIR}")
set(SIM_DEFINES SIM_SDKCONFIG="${SIM_SDKCONFIG}" LV_CONF_KCONFIG_EXTERNAL_INCLUDE="sim_lv_kconfig.h")
if(SIM_ROTATION)
  list(APPEND SIM_DEFINES SIM_ROTATION=${SIM_ROTATION})
endif()
if(SIM_SANITIZE)
  add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined)
  add_link_options(-fsanitize=address,undefined)
endif()

file(GLOB_RECURSE LV_SOURCES "${LVGL}/src/*.c")
add_library(lvgl_sim STATIC ${LV_SOURCES})
target_include_directories(lvgl_sim PUBLIC ${SIM_INCLUDES} "${LVGL}" "${LVGL}/include")
target_compile_definitions(lvgl_sim PUBLIC ${SIM_DEFINES})
target_compile_options(lvgl_sim PRIVATE -w)

add_executable(virtual_panel
  sim_main.cpp sim_runtime.cpp sim_hw.cpp sim_wifi.cpp ${APP_SOURCES})
target_include_directories(virtual_panel PRIVATE ${SIM_INCLUDES} "${ESP}/main" "${ESP}/main/ui" "${ESP}/main/compat"
  "${CJSON}" "${ESP}/components/tessera_ws10/include")
target_compile_definitions(virtual_panel PRIVATE
  SIM_PARTITIONS="${ESP}/partitions.csv" SIM_FW_VERSION="${FW_VERSION}" CJSON_NESTING_LIMIT=${CJSON_LIMIT})
target_link_libraries(virtual_panel PRIVATE lvgl_sim pthread)
# The wall clock and the /store partition: see sim_runtime.cpp.
target_link_options(virtual_panel PRIVATE -rdynamic
  -Wl,--wrap=time -Wl,--wrap=gettimeofday -Wl,--wrap=settimeofday -Wl,--wrap=fopen -Wl,--wrap=fclose
  -Wl,--wrap=fwrite -Wl,--wrap=rename -Wl,--wrap=unlink -Wl,--wrap=remove -Wl,--wrap=stat -Wl,--wrap=pthread_create
  -Wl,--wrap=lv_draw_sw_fill)
# Warnings as the firmware's own code should keep them low; the stand-ins and firmware sources are checked here.
set_source_files_properties(sim_main.cpp sim_runtime.cpp sim_hw.cpp sim_wifi.cpp PROPERTIES COMPILE_OPTIONS "-Wall;-Wextra;-Wno-unused-parameter")
