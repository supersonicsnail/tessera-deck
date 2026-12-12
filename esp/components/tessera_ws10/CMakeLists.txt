idf_component_register(
    SRCS "tessera_ws10.c" "frame_pipe.c" "turned_draw.c" "display_bench.c" "prof_sampler.c"
    INCLUDE_DIRS "include"
    LDFRAGMENTS "linker.lf"
    REQUIRES esp_driver_i2c esp_lcd
    PRIV_REQUIRES esp_hw_support esp_driver_gpio esp_driver_ppa esp_driver_dma esp_timer esp_mm esp_driver_gptimer riscv
)
target_link_libraries(${COMPONENT_LIB} INTERFACE
    "-Wl,--wrap=lv_draw_sw_fill"
    "-Wl,--wrap=lv_malloc_core"
    "-Wl,--wrap=lv_free_core"
    "-Wl,--wrap=lv_realloc_core"
)
