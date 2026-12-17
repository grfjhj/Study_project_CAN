# Device/CMakeLists.txt

option(
    DAY13_DMA_SUBMIT_FAIL_TEST
    "Inject one LCD DMA submission failure"
    OFF
)

option(
    DAY13_DMA_TIMEOUT_TEST
    "Inject one LCD DMA completion timeout"
    OFF
)

if(DAY13_DMA_SUBMIT_FAIL_TEST AND DAY13_DMA_TIMEOUT_TEST)
    message(
        FATAL_ERROR
        "Enable only one Day 13 DMA fault test"
    )
endif()
idf_component_register(
    SRCS
        "SRC/device_lcd.c"
        "SRC/device_touch.c"

    INCLUDE_DIRS
        "INC"

    REQUIRES
        common

    PRIV_REQUIRES
        BSP
        Platform
        esp_lcd
        esp_driver_gpio
        esp_timer
        freertos
        heap
)

target_compile_definitions(${COMPONENT_LIB} PRIVATE
    DAY13_DMA_SUBMIT_FAIL_TEST=$<BOOL:${DAY13_DMA_SUBMIT_FAIL_TEST}>
    DAY13_DMA_TIMEOUT_TEST=$<BOOL:${DAY13_DMA_TIMEOUT_TEST}>
)