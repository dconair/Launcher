cmake_minimum_required(VERSION 3.13)
include(pico_sdk_import.cmake)
project(picocalc_launcher)

pico_sdk_init()

add_executable(picocalc_launcher PicoCalc_Launcher_ST7365P.cpp)

target_include_directories(picocalc_launcher PRIVATE ${CMAKE_SOURCE_DIR}/lvgl)
target_link_libraries(picocalc_launcher PRIVATE pico_stdlib hardware_spi)

pico_add_extra_outputs(picocalc_launcher)