# Platform/CMakeLists.txt

idf_component_register(
    SRCS
        "SRC/platform_log.c"
        "SRC/platform_nvs.c"

    INCLUDE_DIRS
        "INC"

    REQUIRES
        common

    PRIV_REQUIRES
        esp_timer
        log
        freertos
        nvs_flash
)