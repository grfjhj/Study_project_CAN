# BSP/CMakeLists.txt

idf_component_register(
    SRCS
        "SRC/bsp_can.c"
        "SRC/bsp_spi.c"

    INCLUDE_DIRS
        "INC"

    REQUIRES
        common
        esp_lcd

    PRIV_REQUIRES
        driver
        esp_driver_spi
        Platform
)