# APP/CMakeLists.txt

idf_component_register(
    SRCS
        "SRC/app_lvgl.c"

    INCLUDE_DIRS
        "INC"

    REQUIRES
        common

    PRIV_REQUIRES
        Device
        Service
        Platform
        freertos
)