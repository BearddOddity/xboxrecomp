cmake_minimum_required(VERSION 3.20)
project(gpu_vulkan_regression C)
enable_testing()
include(../../src/video/gpu_vulkan_shaders.cmake)

# Each test draws with the CPU rasteriser and then with the Vulkan back end, and
# the two have to match. The pictures are the D3D11 back end's own tests, plus
# gpu_vulkan_test.c. Every test is built twice: as the device is, and "least",
# which uses none of the features only some graphics cards have.
set(SDK ${CMAKE_CURRENT_SOURCE_DIR}/../..)
foreach(t IN ITEMS "scenes;${CMAKE_CURRENT_SOURCE_DIR}/gpu_vulkan_test.c"
                   "points;${SDK}/tests/gpu_d3d11_points/gpu_d3d11_points_test.c"
                   "shadow-map;${SDK}/tests/gpu_d3d11_shadow_map/gpu_d3d11_shadow_map_test.c"
                   "dot-stages;${SDK}/tests/gpu_d3d11_dot_stages/gpu_d3d11_dot_stages_test.c"
                   "state;${SDK}/tests/gpu_d3d11_state/gpu_d3d11_state_test.c"
                   "depth-resize;${SDK}/tests/gpu_d3d11_depth_resize/gpu_d3d11_depth_resize_test.c"
                   "w-buffer;${SDK}/tests/gpu_d3d11_w_buffer/gpu_d3d11_w_buffer_test.c"
                   "volume;${SDK}/tests/gpu_d3d11_volume/gpu_d3d11_volume_test.c"
                   "pixel-opt-in;${SDK}/tests/gpu_d3d11_pixel_opt_in/gpu_d3d11_pixel_opt_in_test.c"
                   "image-blit;${SDK}/tests/nv2a_image_blit/nv2a_image_blit_test.c")
    list(GET t 0 name)
    list(GET t 1 file)
    foreach(kind IN ITEMS "" "-least")
        set(exe gpu-vulkan-${name}${kind}-test)
        add_executable(${exe} ${file}
            ${SDK}/src/kernel/nv2a_pb_exec.c
            ${SDK}/src/kernel/nv2a_vsh_interp.c
            ${SDK}/src/kernel/nv2a_combiner.c
            ${SDK}/src/kernel/nv2a_flip_hold.c)
        gpu_vulkan_sources(${exe})
        target_include_directories(${exe} PRIVATE ${SDK}/src/kernel ${SDK}/src/video ${SDK}/src)
        if(name STREQUAL "image-blit")          # its pictures on a back end too
            target_compile_definitions(${exe} PRIVATE TEST_D3D11)
        endif()
        target_compile_definitions(${exe} PRIVATE TEST_BACK_END)
        if(kind)
            target_compile_definitions(${exe} PRIVATE GPU_VULKAN_LEAST)
        endif()
        if(MSVC)
            target_compile_definitions(${exe} PRIVATE _CRT_SECURE_NO_WARNINGS)
            target_compile_options(${exe} PRIVATE "/FI${CMAKE_CURRENT_SOURCE_DIR}/as_vulkan.h")
        else()
            target_compile_options(${exe} PRIVATE "SHELL:-include ${CMAKE_CURRENT_SOURCE_DIR}/as_vulkan.h")
        endif()
        if(NOT WIN32)
            find_package(Threads REQUIRED)
            target_link_libraries(${exe} PRIVATE Threads::Threads m)
        endif()
        add_test(NAME gpu-vulkan-${name}${kind} COMMAND ${exe})
        # With the validation layer on (VK_LOADER_LAYERS_ENABLE=*validation), a
        # right picture drawn in a way Vulkan does not allow fails too.
        set_tests_properties(gpu-vulkan-${name}${kind} PROPERTIES
            FAIL_REGULAR_EXPRESSION "VUID-;SYNC-HAZARD")
    endforeach()
endforeach()
