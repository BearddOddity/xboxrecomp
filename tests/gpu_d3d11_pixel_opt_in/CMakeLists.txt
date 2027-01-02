cmake_minimum_required(VERSION 3.20)
project(gpu_d3d11_pixel_opt_in_regression C)
enable_testing()
# The back end is Windows only. Elsewhere this folder has no test.
if(WIN32)
    add_executable(gpu-d3d11-pixel-opt-in-test gpu_d3d11_pixel_opt_in_test.c
        ../../src/video/gpu_d3d11.c
        ../../src/video/gpu_hlsl.c
        ../../src/kernel/nv2a_pb_exec.c
        ../../src/kernel/nv2a_vsh_interp.c
        ../../src/kernel/nv2a_combiner.c
        ../../src/kernel/nv2a_flip_hold.c)
    target_include_directories(gpu-d3d11-pixel-opt-in-test PRIVATE
        ../../src/kernel ../../src/video ../../src)
    # The software device, so that every host draws the same.
    target_compile_definitions(gpu-d3d11-pixel-opt-in-test PRIVATE
        _CRT_SECURE_NO_WARNINGS GPU_D3D11_DRIVER=D3D_DRIVER_TYPE_WARP)
    target_link_libraries(gpu-d3d11-pixel-opt-in-test PRIVATE d3d11 dxgi dxguid d3dcompiler)
    add_test(NAME gpu-d3d11-pixel-opt-in COMMAND gpu-d3d11-pixel-opt-in-test)
endif()
