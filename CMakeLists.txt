cmake_minimum_required(VERSION 3.22)
option(BOX2_HARDWARE_TEST "Build the original BOX2 hardware test" OFF)
set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/driver")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
idf_build_set_property(MINIMAL_BUILD ON)
# ESP-IDF scans component requirements in a separate CMake process.
idf_build_set_property(BOX2_HARDWARE_TEST "${BOX2_HARDWARE_TEST}")
project(esp32_box2)
