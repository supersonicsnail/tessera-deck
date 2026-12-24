#!/usr/bin/env bash
# The parts of an ESP-IDF configure that tests/sim and tests/native build from, without a firmware build:
# the firmware's sdkconfig.h, and LVGL and cJSON from esp/managed_components.
#
#   tools/ci/sim_inputs.sh paths   what a job caches (for tests/sim and tests/native this is all of ESP-IDF they need)
#   tools/ci/sim_inputs.sh key     a hash of everything those files come from
#   tools/ci/sim_inputs.sh make    makes them; needs ESP-IDF at /opt/esp (tools/ci/idf-slim.Dockerfile)
#
# CI saves `paths` under `key`, so only a change to the configuration, the components or ESP-IDF runs `make`.
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")/../.."
SDKCONFIG_H=esp/build/idf6/config/sdkconfig.h
LVGL=esp/managed_components/lvgl__lvgl
PATHS=("$SDKCONFIG_H" "$LVGL/src" "$LVGL/include" "$LVGL/lvgl.h" "$LVGL/lvgl_private.h" "$LVGL/lv_version.h"
       esp/managed_components/espressif__cjson/cJSON)

case "${1:-}" in
    paths) printf '%s\n' "${PATHS[@]}" ;;
    key)  # tracked files only, so the answer is the same before and after a build
        git ls-files -s -- tools/ci/idf-slim.Dockerfile tools/ci/idf-env.sh tools/ci/sim_inputs.sh \
            esp/CMakeLists.txt esp/dependencies.lock 'esp/sdkconfig*' 'esp/**/CMakeLists.txt' 'esp/**/Kconfig*' \
            'esp/**/idf_component.yml' | sha256sum | cut -c1-20 ;;
    make)
        . tools/ci/idf-env.sh
        before="$(mktemp)"; cp esp/sdkconfig "$before"
        (cd esp && idf.py -B build/idf6 reconfigure)
        cat "$before" > esp/sdkconfig; rm "$before"  # the configure rewrites it; the checkout stays clean
        ls -d "${PATHS[@]}" ;;
    *) sed -n '2,/^set -e/p' "$0" | grep '^#' | sed 's/^# \{0,1\}//'; exit 2 ;;
esac
