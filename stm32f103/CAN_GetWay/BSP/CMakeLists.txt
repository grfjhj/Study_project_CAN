add_library(geteway_bsp INTERFACE)

target_sources(geteway_bsp INTERFACE
    "${CMAKE_CURRENT_SOURCE_DIR}/SRC/bsp_adc.c"
    "${CMAKE_CURRENT_SOURCE_DIR}/SRC/bsp_can.c"
)

target_include_directories(geteway_bsp INTERFACE
    "${CMAKE_CURRENT_SOURCE_DIR}/INC"
)