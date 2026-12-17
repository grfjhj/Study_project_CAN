option(DAY12_LCD_TEST "Run the Day 12 LCD and CAN test" OFF)

idf_component_register(SRCS "main.c"
                       PRIV_REQUIRES spi_flash esp_psram common Platform Service Device freertos
                       INCLUDE_DIRS "")

target_compile_definitions(${COMPONENT_LIB} PRIVATE
    DAY08_CACHE_TEST=$<BOOL:${DAY08_CACHE_TEST}>
    DAY12_LCD_TEST=$<BOOL:${DAY12_LCD_TEST}>
)
