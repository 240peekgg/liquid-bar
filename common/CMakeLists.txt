find_package(PkgConfig REQUIRED)
pkg_check_modules(WAYLAND_CLIENT REQUIRED wayland-client)
pkg_check_modules(VULKAN REQUIRED vulkan)
pkg_check_modules(CAIRO REQUIRED cairo)
pkg_check_modules(PANGOCAIRO REQUIRED pangocairo)
pkg_check_modules(RSVG REQUIRED librsvg-2.0)
pkg_check_modules(GIO REQUIRED gio-2.0 gio-unix-2.0)
pkg_check_modules(PIPEWIRE REQUIRED libpipewire-0.3)

find_program(WAYLAND_SCANNER wayland-scanner REQUIRED)
find_program(GLSLC glslc REQUIRED)

find_path(VULKAN_HEADER_DIR vulkan/vulkan_wayland.h
    HINTS ${VULKAN_INCLUDE_DIRS} /usr/include /usr/local/include
)
if(NOT VULKAN_HEADER_DIR)
    message(FATAL_ERROR "vulkan/vulkan_wayland.h not found. Install vulkan-headers (Arch/Fedora) or libvulkan-dev (Debian/Ubuntu).")
endif()

set(PROTO_DIR "${CMAKE_SOURCE_DIR}/protocols")
set(SHADER_DIR "${CMAKE_SOURCE_DIR}/shaders")
set(COMMON_GEN_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
file(MAKE_DIRECTORY "${COMMON_GEN_DIR}")

function(generate_wayland_protocol XML_FILE BASE_NAME)
    set(HDR "${COMMON_GEN_DIR}/${BASE_NAME}-client-protocol.h")
    set(SRC "${COMMON_GEN_DIR}/${BASE_NAME}-protocol.c")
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
    set(COMMON_GENERATED_SOURCES ${COMMON_GENERATED_SOURCES} "${SRC}" "${HDR}" PARENT_SCOPE)
endfunction()

function(compile_vk_shader SHADER_NAME)
    set(IN_FILE "${SHADER_DIR}/${SHADER_NAME}")
    set(OUT_HDR "${COMMON_GEN_DIR}/${SHADER_NAME}.spv.h")
    add_custom_command(
        OUTPUT "${OUT_HDR}"
        COMMAND ${GLSLC} -O -mfmt=c "${IN_FILE}" -o "${OUT_HDR}"
        DEPENDS "${IN_FILE}"
        COMMENT "Compiling Vulkan SPIR-V shader ${SHADER_NAME}"
    )
    set(COMMON_GENERATED_SHADERS ${COMMON_GENERATED_SHADERS} "${OUT_HDR}" PARENT_SCOPE)
endfunction()

set(COMMON_GENERATED_SOURCES "")
generate_wayland_protocol("${PROTO_DIR}/xdg-shell.xml" "xdg-shell")
generate_wayland_protocol("${PROTO_DIR}/wlr-layer-shell-unstable-v1.xml" "wlr-layer-shell-unstable-v1")
generate_wayland_protocol("${PROTO_DIR}/plasma-window-management.xml" "plasma-window-management")
generate_wayland_protocol("${PROTO_DIR}/zkde-screencast-unstable-v1.xml" "zkde-screencast-unstable-v1")

set(COMMON_GENERATED_SHADERS "")
compile_vk_shader("fullscreen.vert")
compile_vk_shader("rect.vert")
compile_vk_shader("blur.frag")
compile_vk_shader("glass.frag")
compile_vk_shader("snow.frag")
compile_vk_shader("ui.frag")

add_library(liquid_common STATIC
    math/dock_anim.h
    ipc/glass_state.h
    config/config.cpp
    config/config.h
    platform/backdrop_capture.cpp
    platform/backdrop_capture.h
    platform/desktop_apps.cpp
    platform/desktop_apps.h
    platform/monitor_info.h
    platform/shm_buffer.h
    render/glass_renderer.cpp
    render/glass_renderer.h
    ${COMMON_GENERATED_SOURCES}
    ${COMMON_GENERATED_SHADERS}
)

target_include_directories(liquid_common PUBLIC
    "${VULKAN_HEADER_DIR}"
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${CMAKE_CURRENT_SOURCE_DIR}/math"
    "${CMAKE_CURRENT_SOURCE_DIR}/ipc"
    "${CMAKE_CURRENT_SOURCE_DIR}/config"
    "${CMAKE_CURRENT_SOURCE_DIR}/platform"
    "${CMAKE_CURRENT_SOURCE_DIR}/render"
    "${COMMON_GEN_DIR}"
    ${WAYLAND_CLIENT_INCLUDE_DIRS}
    ${VULKAN_INCLUDE_DIRS}
    ${CAIRO_INCLUDE_DIRS}
    ${PANGOCAIRO_INCLUDE_DIRS}
    ${RSVG_INCLUDE_DIRS}
    ${GIO_INCLUDE_DIRS}
    ${PIPEWIRE_INCLUDE_DIRS}
)

target_link_libraries(liquid_common PUBLIC
    ${WAYLAND_CLIENT_LIBRARIES}
    ${VULKAN_LIBRARIES}
    ${CAIRO_LIBRARIES}
    ${PANGOCAIRO_LIBRARIES}
    ${RSVG_LIBRARIES}
    ${GIO_LIBRARIES}
    ${PIPEWIRE_LIBRARIES}
    pthread
    m
)

target_compile_options(liquid_common PRIVATE
    -O2 -Wall -Wextra -Wno-missing-field-initializers
)
