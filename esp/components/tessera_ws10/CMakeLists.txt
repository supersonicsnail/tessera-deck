idf_component_register(
    SRCS "tessera_ws10.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_driver_i2c esp_lcd
    PRIV_REQUIRES esp_hw_support esp_driver_gpio
)
