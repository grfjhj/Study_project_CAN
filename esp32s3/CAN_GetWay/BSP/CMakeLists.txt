# BSP/CMakeLists.txt

idf_component_register(
    SRCS "SRC/bsp_can.c"
    INCLUDE_DIRS "INC"
    REQUIRES common 
    PRIV_REQUIRES driver
)