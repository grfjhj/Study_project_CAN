# Platform/CMakeLists.txt

idf_component_register(
    SRCS "SRC/platform_log.c"
    INCLUDE_DIRS "INC"
    PRIV_REQUIRES esp_timer log freertos
)
