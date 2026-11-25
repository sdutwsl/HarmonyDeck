cmake_minimum_required(VERSION 3.5.0)
project(harmonydeck C CXX)
set(CMAKE_CXX_STANDARD 17)

include_directories(
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/protocols
    ${CMAKE_CURRENT_SOURCE_DIR}/compositor
)

set(PROTOCOL_SRCS
    protocols/xdg-shell-protocol.c
    protocols/viewporter-server-protocol.c
    protocols/pointer-constraints-unstable-v1-protocol.c
    protocols/relative-pointer-unstable-v1-protocol.c
)

add_library(harmonydeck SHARED
    napi_init.cpp
    probe.c
    compositor/hd_compositor.c
    ${PROTOCOL_SRCS}
)

target_link_libraries(harmonydeck PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/libs/arm64-v8a/libwayland-server.a
    ${CMAKE_CURRENT_SOURCE_DIR}/libs/arm64-v8a/libffi.a
    libace_napi.z.so
    libhilog_ndk.z.so
    libnative_window.so
    libqos.so
    vulkan
)
