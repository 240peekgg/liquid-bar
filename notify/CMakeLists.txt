add_executable(liquid-notify
    src/main.cpp
    src/core/notify_types.h
    src/core/notify_app.h
    src/core/notify_app.cpp
    src/dbus/notify_dbus.cpp
    src/render/notify_render.cpp
)

target_include_directories(liquid-notify PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/core"
)

target_link_libraries(liquid-notify PRIVATE
    liquid_common
)

target_compile_options(liquid-notify PRIVATE
    -O2 -Wall -Wextra -Wno-missing-field-initializers
)
