idf_component_register(SRCS "main.c"
                       PRIV_REQUIRES spi_flash esp_psram common Platform Service APP
                       INCLUDE_DIRS "")

target_compile_definitions(${COMPONENT_LIB} PRIVATE
    DAY08_CACHE_TEST=$<BOOL:${DAY08_CACHE_TEST}>
)
