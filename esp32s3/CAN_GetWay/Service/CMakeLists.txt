# Service/CMakeLists.txt

idf_component_register(
    SRCS
        "SRC/service_can.c"
        "SRC/service_can_buffer.c"
        "SRC/service_data.c"
        "SRC/service_config.c"
        "SRC/service_monitor.c"
    INCLUDE_DIRS "INC"
    REQUIRES common
    PRIV_REQUIRES BSP Platform freertos
)
