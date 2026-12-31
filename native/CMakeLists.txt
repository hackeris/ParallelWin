cmake_minimum_required(VERSION 3.20)
project(hondows_native LANGUAGES CXX ASM)
option(WITH_ZINK "Build the experimental WGL to Mesa bridge" OFF)
option(WITH_D3D12_TEST "Enable the application-local D3D12 test transport" OFF)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
get_filename_component(HONDOWS_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)
set(POCKETNT_SOURCE "${HONDOWS_ROOT}" CACHE PATH "The PocketNT tree with kernel/, driver/ and setup/")
add_compile_options("-ffile-prefix-map=${HONDOWS_ROOT}=.")

file(GLOB kernel_sources CONFIGURE_DEPENDS
    "${POCKETNT_SOURCE}/kernel/src/*.cpp"
    "${POCKETNT_SOURCE}/kernel/src/*.S"
    "${POCKETNT_SOURCE}/kernel/src/nt/*.cpp"
    "${POCKETNT_SOURCE}/kernel/src/win32k/*.cpp")
# The HarmonyOS trap implementation handles both signal dispatch and ARM64 state.
list(FILTER kernel_sources EXCLUDE REGEX "/trap_arm64[.]cpp$")
add_library(nt_kernel OBJECT ${kernel_sources} filesystem/hard_links.cpp)
target_include_directories(nt_kernel PRIVATE filesystem graphics)
target_compile_options(nt_kernel PRIVATE
    -ffixed-x18 -fno-sanitize=shadow-call-stack -fno-rtti
    -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers)
set_target_properties(nt_kernel PROPERTIES
    POSITION_INDEPENDENT_CODE ON CXX_VISIBILITY_PRESET hidden)

file(GLOB setup_sources CONFIGURE_DEPENDS "${POCKETNT_SOURCE}/setup/*.cpp")
add_library(nt_setup OBJECT ${setup_sources})
set_target_properties(nt_setup PROPERTIES
    POSITION_INDEPENDENT_CODE ON CXX_VISIBILITY_PRESET hidden)

add_executable(pocketnt cli/kernel_cli.cpp $<TARGET_OBJECTS:nt_kernel>)
target_link_options(pocketnt PRIVATE -static -Wl,-z,noexecstack -Wl,--image-base=0x20000000)
add_executable(pntsetup cli/setup_cli.cpp $<TARGET_OBJECTS:nt_setup>)
target_link_options(pntsetup PRIVATE -static)

add_library(hondows_child SHARED
    session/child_entry.cpp
    session/windows_root.cpp
    graphics/graphics_probe.cpp
    $<TARGET_OBJECTS:nt_kernel>
    $<TARGET_OBJECTS:nt_setup>)
if(WITH_ZINK)
    target_compile_definitions(hondows_child PRIVATE WITH_ZINK)
    target_sources(hondows_child PRIVATE graphics/opengl_probe.cpp graphics/opengl_renderer.cpp)
endif()
target_include_directories(hondows_child PRIVATE ../graphics "${POCKETNT_SOURCE}/kernel/src" "${POCKETNT_SOURCE}/driver/common")
target_link_options(hondows_child PRIVATE -Wl,--exclude-libs,ALL)
target_link_libraries(hondows_child PRIVATE ipc_capi)
add_library(hondows SHARED
    audio/playback.cpp
    host/application.cpp
    host/display.cpp
    host/desktop_gl.cpp
    session/windows_root.cpp
    graphics/graphics_launcher.cpp)
target_include_directories(hondows PRIVATE audio session graphics "${POCKETNT_SOURCE}/driver/common")
target_link_libraries(hondows PRIVATE child_process ipc_capi libace_napi.z.so native_window native_buffer EGL GLESv3 qos uv ohaudio hilog_ndk.z)

add_library(hondows_renderer SHARED
    graphics/renderer_probe.cpp
    ${POCKETNT_SOURCE}/driver/gpu/bptc.cpp
    ${POCKETNT_SOURCE}/driver/gpu/dxbc.cpp
    ${POCKETNT_SOURCE}/driver/gpu/server.cpp)
target_include_directories(hondows_renderer PRIVATE graphics "${POCKETNT_SOURCE}/driver/gpu")
set_source_files_properties(${POCKETNT_SOURCE}/driver/gpu/server.cpp PROPERTIES COMPILE_DEFINITIONS main=pocketnt_gpu_main)
set_target_properties(hondows_renderer PROPERTIES CXX_VISIBILITY_PRESET hidden)
target_link_options(hondows_renderer PRIVATE -Wl,--exclude-libs,ALL)
target_link_libraries(hondows_renderer PRIVATE vulkan native_buffer native_window)

# Windows Vulkan ICD requests load this daemon on demand in their own native
# child. Keep it out of the desktop, Direct3D and OpenGL processes.
add_library(hondows_vulkan SHARED
    ${POCKETNT_SOURCE}/driver/vulkan/main.cpp
    ${POCKETNT_SOURCE}/driver/vulkan/daemon_loop.cpp
    ${POCKETNT_SOURCE}/driver/vulkan/server_dispatch.cpp
    ${POCKETNT_SOURCE}/driver/vulkan/triangle.cpp)
set_target_properties(hondows_vulkan PROPERTIES CXX_VISIBILITY_PRESET hidden)
if(WITH_D3D12_TEST)
    target_compile_definitions(nt_kernel PRIVATE PW12_TEST=1)
    target_compile_definitions(hondows_vulkan PRIVATE PW12_TEST=1)
endif()
target_link_options(hondows_vulkan PRIVATE -Wl,--exclude-libs,ALL)
target_link_libraries(hondows_vulkan PRIVATE vulkan native_buffer native_window)
