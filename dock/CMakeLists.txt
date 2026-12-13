cmake_minimum_required(VERSION 3.20)
project(liquid-dock LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(PkgConfig REQUIRED)
pkg_check_modules(WAYLAND_CLIENT REQUIRED wayland-client)
pkg_check_modules(WAYLAND_CURSOR REQUIRED wayland-cursor)
pkg_check_modules(VULKAN REQUIRED vulkan)
pkg_check_modules(CAIRO REQUIRED cairo)
pkg_check_modules(PANGOCAIRO REQUIRED pangocairo)
pkg_check_modules(RSVG REQUIRED librsvg-2.0)
pkg_check_modules(GIO REQUIRED gio-2.0)
pkg_check_modules(PIPEWIRE REQUIRED libpipewire-0.3)
pkg_check_modules(XKBCOMMON REQUIRED xkbcommon)

find_program(WAYLAND_SCANNER wayland-scanner REQUIRED)
find_program(GLSLC glslc REQUIRED)

find_path(VULKAN_HEADER_DIR vulkan/vulkan_wayland.h
    HINTS ${VULKAN_INCLUDE_DIRS} /usr/include /usr/local/include
)
if(NOT VULKAN_HEADER_DIR)
    message(FATAL_ERROR "vulkan/vulkan_wayland.h not found. Install vulkan-headers (Arch) / vulkan-headers (Fedora) / libvulkan-dev (Debian/Ubuntu).")
endif()

set(PROTO_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../protocols")
set(SHADER_DIR "${CMAKE_CURRENT_SOURCE_DIR}/shaders")
set(GEN_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
file(MAKE_DIRECTORY "${GEN_DIR}")

function(generate_wayland_protocol XML_FILE BASE_NAME)
    set(HDR "${GEN_DIR}/${BASE_NAME}-client-protocol.h")
    set(SRC "${GEN_DIR}/${BASE_NAME}-protocol.c")
    add_custom_command(
        OUTPUT "${HDR}"
        COMMAND ${WAYLAND_SCANNER} client-header "${XML_FILE}" "${HDR}"
        DEPENDS "${XML_FILE}"
        COMMENT "Generating ${BASE_NAME}-client-protocol.h"
    )
    add_custom_command(
        OUTPUT "${SRC}"
        COMMAND ${WAYLAND_SCANNER} private-code "${XML_FILE}" "${SRC}"
        DEPENDS "${XML_FILE}"
        COMMENT "Generating ${BASE_NAME}-protocol.c"
    )
    set(GENERATED_SOURCES ${GENERATED_SOURCES} "${SRC}" "${HDR}" PARENT_SCOPE)
endfunction()

function(compile_vk_shader SHADER_NAME)
    set(IN_FILE "${SHADER_DIR}/${SHADER_NAME}")
    set(OUT_HDR "${GEN_DIR}/${SHADER_NAME}.spv.h")
    add_custom_command(
        OUTPUT "${OUT_HDR}"
        COMMAND ${GLSLC} -O -mfmt=c "${IN_FILE}" -o "${OUT_HDR}"
        DEPENDS "${IN_FILE}"
        COMMENT "Compiling Vulkan SPIR-V shader ${SHADER_NAME}"
    )
    set(GENERATED_SHADERS ${GENERATED_SHADERS} "${OUT_HDR}" PARENT_SCOPE)
endfunction()

set(GENERATED_SOURCES "")
generate_wayland_protocol("${PROTO_DIR}/xdg-shell.xml" "xdg-shell")
generate_wayland_protocol("${PROTO_DIR}/wlr-layer-shell-unstable-v1.xml" "wlr-layer-shell-unstable-v1")
generate_wayland_protocol("${PROTO_DIR}/plasma-window-management.xml" "plasma-window-management")
generate_wayland_protocol("${PROTO_DIR}/zkde-screencast-unstable-v1.xml" "zkde-screencast-unstable-v1")

set(GENERATED_SHADERS "")
compile_vk_shader("fullscreen.vert")
compile_vk_shader("rect.vert")
compile_vk_shader("blur.frag")
compile_vk_shader("glass.frag")
compile_vk_shader("snow.frag")
compile_vk_shader("ui.frag")

add_executable(liquid-dock
    src/main.cpp
    src/config.cpp
    src/config.h
    src/desktop_apps.cpp
    src/desktop_apps.h
    src/backdrop_capture.cpp
    src/backdrop_capture.h
    src/glass_renderer.cpp
    src/glass_renderer.h
    src/launcher_ui.cpp
    src/launcher_ui.h
    src/window_preview.cpp
    src/window_preview.h
    src/settings_ui.cpp
    src/settings_ui.h
    src/dock_app.cpp
    src/dock_app.h
    src/dock_anim.h
    src/dock_window_logic.h
    src/shm_buffer.h
    ${GENERATED_SOURCES}
    ${GENERATED_SHADERS}
)

target_include_directories(liquid-dock PRIVATE
    "${VULKAN_HEADER_DIR}"
    "${CMAKE_CURRENT_SOURCE_DIR}/../common"
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${GEN_DIR}"
    ${WAYLAND_CLIENT_INCLUDE_DIRS}
    ${WAYLAND_CURSOR_INCLUDE_DIRS}
    ${VULKAN_INCLUDE_DIRS}
    ${CAIRO_INCLUDE_DIRS}
    ${PANGOCAIRO_INCLUDE_DIRS}
    ${RSVG_INCLUDE_DIRS}
    ${GIO_INCLUDE_DIRS}
    ${PIPEWIRE_INCLUDE_DIRS}
    ${XKBCOMMON_INCLUDE_DIRS}
)

target_link_libraries(liquid-dock PRIVATE
    ${WAYLAND_CLIENT_LIBRARIES}
    ${WAYLAND_CURSOR_LIBRARIES}
    ${VULKAN_LIBRARIES}
    ${CAIRO_LIBRARIES}
    ${PANGOCAIRO_LIBRARIES}
    ${RSVG_LIBRARIES}
    ${GIO_LIBRARIES}
    ${PIPEWIRE_LIBRARIES}
    ${XKBCOMMON_LIBRARIES}
    pthread
    m
)

target_compile_options(liquid-dock PRIVATE
    -O2 -Wall -Wextra -Wno-missing-field-initializers
)
