cmake_minimum_required(VERSION 3.5.0)
project(harmonydeck C CXX ASM)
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
    glibc_broker.cpp
    hd_audio.c
    probe.c
    compositor/hd_compositor.c
    ${PROTOCOL_SRCS}
)
set_source_files_properties(compositor/hd_compositor.c PROPERTIES COMPILE_OPTIONS "-O3")
target_include_directories(harmonydeck PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../../../../../artifacts/wine-ohos
)

target_link_libraries(harmonydeck PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/libs/arm64-v8a/libwayland-server.a
    ${CMAKE_CURRENT_SOURCE_DIR}/libs/arm64-v8a/libffi.a
    libace_napi.z.so
    libchild_process.so
    libhilog_ndk.z.so
    libipc_capi.so
    libnative_window.so
    libohaudio.so
    libqos.so
    vulkan
)

add_library(hd_glibc_child SHARED glibc_child.c glibc_enter.S)
target_link_libraries(hd_glibc_child PRIVATE libhilog_ndk.z.so)

add_library(hd_virgl_child SHARED virgl_child.c)
target_link_libraries(hd_virgl_child PRIVATE libhilog_ndk.z.so libipc_capi.so vulkan)

add_library(hd_fex_child SHARED fex_child.cpp)
target_link_libraries(hd_fex_child PRIVATE libhilog_ndk.z.so libqos.so)
