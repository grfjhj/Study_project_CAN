# Device/CMakeLists.txt

idf_component_register(
    SRCS
        "SRC/device_lcd.c"

    INCLUDE_DIRS
        "INC"

    REQUIRES
        common

    PRIV_REQUIRES
        BSP
        Platform
        esp_lcd
        esp_driver_gpio
        freertos
        heap
)