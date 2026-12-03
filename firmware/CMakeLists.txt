cmake_minimum_required(VERSION 3.16)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
add_compile_options($<$<COMPILE_LANGUAGE:CXX>:-std=gnu++17>)
project(esp32_bt_kws_smart_home)

