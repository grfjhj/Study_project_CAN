# Service/CMakeLists.txt

idf_component_register(
    SRCS "SRC/service_can.c"
    INCLUDE_DIRS "INC"
    REQUIRES common
    PRIV_REQUIRES BSP Platform freertos
)
