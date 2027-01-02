# The runtime's notice over the presented frame (osd.h): set from the kernel
# (a movie skipped by holding A), drawn by the windows. Its own library so the
# kernel links it without the windows. Portable: tests/video_osd.
add_library(xbox_osd STATIC osd.c)
target_include_directories(xbox_osd PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(xbox_osd PUBLIC platform)

# Shared FMV player: Media Foundation decode onto a D3D8 texture.
add_library(xbox_video STATIC
    video_player.c
    video_pump.c
    fb_present.c
)
target_include_directories(xbox_video PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/..
)
# xbox_input: the windows record keys in its key table (keyboard.c).
# xbox_nv2a: the window scans out the PVIDEO overlay (nv2a_mmio_hook.c).
target_link_libraries(xbox_video PUBLIC xbox_input xbox_nv2a xbox_osd)
if(TARGET xbox_d3d8)
    target_link_libraries(xbox_video PUBLIC xbox_d3d8)
endif()
if(WIN32)
    # gpu_present.c: the framebuffer window's D3D11 presenter.
    # gpu_d3d11.c: the executor's D3D11 back end (RECOMP_GPU_BACKEND=d3d11),
    # with its shader text from gpu_hlsl.c (portable: tests/gpu_hlsl).
    target_sources(xbox_video PRIVATE gpu_present.c gpu_d3d11.c gpu_hlsl.c)
    target_link_libraries(xbox_video PUBLIC mfplat mfreadwrite mfuuid mf ole32
                          d3d11 dxgi dxguid d3dcompiler)
else()
    # The framebuffer window on POSIX hosts: SDL2, on the process main thread
    # (fb_present_sdl.c), which then also pumps the events the game
    # controllers are read from.
    find_package(SDL2 REQUIRED)
    target_sources(xbox_video PRIVATE fb_present_sdl.c)
    target_link_libraries(xbox_video PUBLIC SDL2::SDL2)
endif()

# gpu_vulkan.c: the executor's Vulkan back end (RECOMP_GPU_BACKEND=vulkan), for
# testing. Off unless asked for: building it takes the Vulkan SDK.
option(XBOXRECOMP_VULKAN "Build the Vulkan render back end (RECOMP_GPU_BACKEND=vulkan)" OFF)
if(XBOXRECOMP_VULKAN)
    include(gpu_vulkan_shaders.cmake)
    gpu_vulkan_sources(xbox_video)
    target_compile_definitions(xbox_video PRIVATE XBOXRECOMP_VULKAN)
    if(NOT WIN32)                   # on Windows the D3D11 back end brings it
        target_sources(xbox_video PRIVATE gpu_hlsl.c)
    endif()
endif()
