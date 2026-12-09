set(CMAKE_SYSTEM_NAME Generic)
set(CMAKE_SYSTEM_PROCESSOR riscv32)
set(CMAKE_C_COMPILER riscv32-esp-elf-gcc)
set(CMAKE_CXX_COMPILER riscv32-esp-elf-g++)
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
# The ESP32-P4's HP core: RV32IMAFC (its PIE extension is left out; LVGL's software drawing does not use it).
set(ARCH "-march=rv32imafc_zicsr_zifencei_zaamo_zalrsc -mabi=ilp32f")
set(CMAKE_C_FLAGS_INIT "${ARCH} -ffunction-sections -fdata-sections")
set(CMAKE_ASM_FLAGS_INIT "${ARCH}")
set(CMAKE_CXX_FLAGS_INIT "${ARCH} -ffunction-sections -fdata-sections -fno-threadsafe-statics")  # no pthreads here
set(CMAKE_EXE_LINKER_FLAGS_INIT "${ARCH} -nostartfiles -Wl,--gc-sections -Wl,--no-warn-rwx-segments")
