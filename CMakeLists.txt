cmake_minimum_required(VERSION 3.20)
project(liquid-bar LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

option(BUILD_TESTING "Build unit tests for animations, window logic, seqlock, and multi-monitor" ON)

find_package(PkgConfig REQUIRED)

add_subdirectory(common)
add_subdirectory(dock)
add_subdirectory(notify)

if(BUILD_TESTING)
    enable_testing()

    find_program(PYTHON3_EXECUTABLE python3)
    if(PYTHON3_EXECUTABLE)
        add_test(NAME test_plasma_panel
                 COMMAND "${PYTHON3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_plasma_panel.py")
    endif()

    add_executable(test_animations tests/test_animations.cpp)
    target_include_directories(test_animations PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/common/math")
    target_compile_options(test_animations PRIVATE -O2 -UNDEBUG -Wall -Wextra)
    add_test(NAME test_animations COMMAND test_animations)

    add_executable(test_icon_art tests/test_icon_art.cpp dock/src/render/icon_art.cpp)
    target_include_directories(test_icon_art PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/dock/src/render")
    target_link_libraries(test_icon_art PRIVATE liquid_common)
    target_compile_options(test_icon_art PRIVATE -UNDEBUG -Wall -Wextra)
    add_test(NAME test_icon_art COMMAND test_icon_art)

    add_executable(test_launcher_index tests/test_launcher_index.cpp)
    target_link_libraries(test_launcher_index PRIVATE launcher_index)
    target_compile_options(test_launcher_index PRIVATE -UNDEBUG -Wall -Wextra)
    add_test(NAME test_launcher_index COMMAND test_launcher_index)

    add_executable(test_window_logic tests/test_window_logic.cpp)
    target_include_directories(test_window_logic PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/dock/src/core")
    target_compile_options(test_window_logic PRIVATE -O2 -UNDEBUG -Wall -Wextra)
    add_test(NAME test_window_logic COMMAND test_window_logic)

    add_executable(test_glass_state tests/test_glass_state.cpp)
    target_include_directories(test_glass_state PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/common/ipc")
    target_link_libraries(test_glass_state PRIVATE pthread)
    target_compile_options(test_glass_state PRIVATE -O2 -UNDEBUG -Wall -Wextra)
    add_test(NAME test_glass_state COMMAND test_glass_state)

    add_executable(test_monitor_selection tests/test_monitor_selection.cpp)
    target_include_directories(test_monitor_selection PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/common/platform")
    target_compile_options(test_monitor_selection PRIVATE -O2 -UNDEBUG -Wall -Wextra)
    add_test(NAME test_monitor_selection COMMAND test_monitor_selection)
endif()
