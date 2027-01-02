# A window to look at: a moving scene, drawn by the Vulkan back end and shown in
# the SDK's own framebuffer window. No game is needed. vulkan_window.c.
cmake_minimum_required(VERSION 3.20)
project(vulkan_window C)
set(CMAKE_C_STANDARD 11)
set(XBOXRECOMP_VULKAN ON CACHE BOOL "" FORCE)
add_subdirectory(../../.. runtime)
add_executable(vulkan-window vulkan_window.c)
target_include_directories(vulkan-window PRIVATE ../../../src/kernel ../../../src/video ../../../src)
target_link_libraries(vulkan-window PRIVATE xboxrecomp)
target_compile_definitions(vulkan-window PRIVATE
    TEST_XBE="${CMAKE_CURRENT_SOURCE_DIR}/../../../tools/conformance/test.xbe")
if(MSVC)
    target_compile_definitions(vulkan-window PRIVATE _CRT_SECURE_NO_WARNINGS)
elseif(NOT WIN32)
    target_link_libraries(vulkan-window PRIVATE m)
endif()
