# The following lines of boilerplate have to be in your project's
# CMakeLists in this exact order for cmake to work correctly
cmake_minimum_required(VERSION 3.16)

set(EXTRA_COMPONENT_DIRS
    "${CMAKE_CURRENT_LIST_DIR}/BSP"
    "${CMAKE_CURRENT_LIST_DIR}/Platform"
    "${CMAKE_CURRENT_LIST_DIR}/Device"
    "${CMAKE_CURRENT_LIST_DIR}/Protocol"
    "${CMAKE_CURRENT_LIST_DIR}/Service"
    "${CMAKE_CURRENT_LIST_DIR}/APP"

    "${CMAKE_CURRENT_LIST_DIR}/../../common"
    )

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
# "Trim" the build. Include the minimal set of components, main, and anything it depends on.
idf_build_set_property(MINIMAL_BUILD ON)
project(CAN_GetWay)
