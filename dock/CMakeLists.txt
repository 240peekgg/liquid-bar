pkg_check_modules(WAYLAND_CURSOR REQUIRED wayland-cursor)
pkg_check_modules(XKBCOMMON REQUIRED xkbcommon)

pkg_check_modules(SQLITE REQUIRED IMPORTED_TARGET sqlite3)
add_library(launcher_index STATIC src/core/launcher_index.cpp)
target_include_directories(launcher_index PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src/core")
target_link_libraries(launcher_index PUBLIC liquid_common PkgConfig::SQLITE)
target_compile_options(launcher_index PRIVATE -Wall -Wextra)

add_executable(liquid-dock
    src/main.cpp
    src/core/dock_app.cpp
    src/core/dock_app.h
    src/core/dock_window_logic.h
    src/wayland/dock_wayland.cpp
    src/input/dock_input.cpp
    src/render/icon_art.cpp
    src/render/dock_cairo_helpers.h
    src/render/dock_layout.cpp
    src/render/dock_render.cpp
    src/ui/launcher_ui.cpp
    src/ui/launcher_ui.h
    src/ui/settings_ui.cpp
    src/ui/settings_ui.h
    src/ui/window_preview.cpp
    src/ui/window_preview.h
)

target_include_directories(liquid-dock PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/core"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/ui"
    ${WAYLAND_CURSOR_INCLUDE_DIRS}
    ${XKBCOMMON_INCLUDE_DIRS}
)

target_link_libraries(liquid-dock PRIVATE
    launcher_index
    ${WAYLAND_CURSOR_LIBRARIES}
    ${XKBCOMMON_LIBRARIES}
)

target_compile_options(liquid-dock PRIVATE
    -O2 -Wall -Wextra -Wno-missing-field-initializers
)
