# Service/CMakeLists.txt

option(DAY08_CACHE_TEST "Run the Day 08 offline cache test" OFF)
option(DAY09_CONFIG_TEST "Submit periodic Day 09 configuration requests" OFF)
option(DAY10_CONFIG_TEST "Run the Day 10 dual-board configuration test" OFF)
option(DAY10_CONFIG_FAULT_TEST "Run the Day 10 configuration response and retry tests" OFF)

# 三种配置测试共用同一请求入口，最多启用一种。
if((DAY09_CONFIG_TEST AND DAY10_CONFIG_TEST) OR
   (DAY09_CONFIG_TEST AND DAY10_CONFIG_FAULT_TEST) OR
   (DAY10_CONFIG_TEST AND DAY10_CONFIG_FAULT_TEST))
    message(FATAL_ERROR
        "Enable at most one of DAY09_CONFIG_TEST, DAY10_CONFIG_TEST and DAY10_CONFIG_FAULT_TEST"
    )
endif()

if(DAY08_CACHE_TEST)
    set(upload_source "SRC/service_mock_upload_test.c")
else()
    set(upload_source "SRC/service_mock_upload.c")
endif()

idf_component_register(
    SRCS
        "SRC/service_can.c"
        "SRC/service_can_buffer.c"
        "SRC/service_data.c"
        "SRC/service_snapshot.c"
        "SRC/service_memory.c"
        "SRC/service_config.c"
        "SRC/service_monitor.c"
        "SRC/service_mock_ui.c"
        "SRC/service_offline_cache.c"
        "SRC/service_node.c"
        "${upload_source}"
    INCLUDE_DIRS "INC"
    REQUIRES common
    PRIV_REQUIRES BSP Platform freertos
)

target_compile_definitions(${COMPONENT_LIB} PRIVATE
    DAY09_CONFIG_TEST=$<BOOL:${DAY09_CONFIG_TEST}>
    DAY10_CONFIG_TEST=$<BOOL:${DAY10_CONFIG_TEST}>
    DAY10_CONFIG_FAULT_TEST=$<BOOL:${DAY10_CONFIG_FAULT_TEST}>
)
