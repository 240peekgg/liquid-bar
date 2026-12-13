cmake_minimum_required(VERSION 3.20)
project(liquid-bar LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

option(BUILD_TESTING "Build unit tests for dock animations and window logic" ON)

add_subdirectory(dock)
add_subdirectory(notify)

if(BUILD_TESTING)
    enable_testing()

    add_executable(test_animations tests/test_animations.cpp)
    target_include_directories(test_animations PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/dock/src")
    target_compile_options(test_animations PRIVATE -O2 -UNDEBUG -Wall -Wextra)
    add_test(NAME test_animations COMMAND test_animations)

    add_executable(test_window_logic tests/test_window_logic.cpp)
    target_include_directories(test_window_logic PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/dock/src")
    target_compile_options(test_window_logic PRIVATE -O2 -UNDEBUG -Wall -Wextra)
    add_test(NAME test_window_logic COMMAND test_window_logic)
endif()
