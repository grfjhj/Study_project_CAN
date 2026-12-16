add_library(geteway_service INTERFACE)

target_sources(geteway_service INTERFACE
    "${CMAKE_CURRENT_SOURCE_DIR}/SRC/sample_service.c"
    "${CMAKE_CURRENT_SOURCE_DIR}/SRC/can_service.c"
    "${CMAKE_CURRENT_SOURCE_DIR}/SRC/config_service.c"
    "${CMAKE_CURRENT_SOURCE_DIR}/SRC/health_service.c"
)

target_include_directories(geteway_service INTERFACE
    "${CMAKE_CURRENT_SOURCE_DIR}/INC"
)