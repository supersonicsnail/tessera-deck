# . tools/ci/idf-env.sh: ESP-IDF from tools/ci/idf-slim.Dockerfile on the PATH, with ccache. Bash, sourced.
# Replaces ESP-IDF's export.sh, which stops when the tools the slim copy leaves out are missing.
export IDF_TOOLS_PATH=/opt/esp IDF_PATH=/opt/esp/idf
export IDF_PYTHON_ENV_PATH="$(echo /opt/esp/python_env/*)" ESP_ROM_ELF_DIR="$(echo /opt/esp/tools/esp-rom-elfs/*)/"
export ESP_IDF_VERSION="$(basename "$IDF_PYTHON_ENV_PATH" | sed 's/^idf\([0-9.]*\)_.*/\1/')" IDF_PYTHON_CHECK_CONSTRAINTS=no
PATH="$IDF_PYTHON_ENV_PATH/bin:$IDF_PATH/tools:$(echo /opt/esp/tools/riscv32-esp-elf/*/riscv32-esp-elf/bin):$(echo /opt/esp/tools/cmake/*/bin):/opt/esp/bin:$PATH"
export PATH IDF_CCACHE_ENABLE=1
