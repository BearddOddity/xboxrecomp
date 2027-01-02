cmake_minimum_required(VERSION 3.20)
project(gpu_hlsl_regression C)
enable_testing()
add_executable(gpu-hlsl-test gpu_hlsl_test.c
    ../../src/video/gpu_hlsl.c
    ../../src/kernel/nv2a_vsh_interp.c)
target_include_directories(gpu-hlsl-test PRIVATE ../../src/video ../../src/kernel)
if(MSVC)
    target_compile_definitions(gpu-hlsl-test PRIVATE _CRT_SECURE_NO_WARNINGS)
elseif(NOT WIN32)
    target_link_libraries(gpu-hlsl-test PRIVATE m)
endif()
set(HLSL_OUT ${CMAKE_CURRENT_BINARY_DIR}/hlsl)
file(MAKE_DIRECTORY ${HLSL_OUT})
add_test(NAME gpu-hlsl COMMAND gpu-hlsl-test ${HLSL_OUT})
set_tests_properties(gpu-hlsl PROPERTIES FIXTURES_SETUP gpu_hlsl_text)

# On Windows the pixel shader runs too, on D3D's software device.
if(WIN32)
    add_executable(gpu-hlsl-pixel-test gpu_hlsl_pixel_test.c ../../src/video/gpu_hlsl.c)
    target_include_directories(gpu-hlsl-pixel-test PRIVATE ../../src/video ../../src/kernel)
    target_link_libraries(gpu-hlsl-pixel-test PRIVATE d3d11 dxguid d3dcompiler)
    add_test(NAME gpu-hlsl-pixel COMMAND gpu-hlsl-pixel-test)
endif()

# With glslangValidator on the path, every entry point must also compile as
# HLSL (to SPIR-V; the D3D compiler itself only runs on Windows).
find_program(GLSLANG_VALIDATOR glslangValidator)
if(GLSLANG_VALIDATOR)
    foreach(e IN ITEMS "vert;vs_screen;pipeline" "geom;gs_cull;pipeline_gs"
                       "frag;ps_comb;pipeline" "frag;ps_comb_w;pipeline" "frag;ps_comb_z;pipeline"
                       "vert;vs_quad;pipeline"
                       "frag;ps_fill;pipeline" "frag;ps_depth;pipeline"
                       "vert;vs_vp;vp_epilogue"
                       "vert;vs_vp;vp_ops")
        list(GET e 0 stage)
        list(GET e 1 entry)
        list(GET e 2 file)
        add_test(NAME gpu-hlsl-${file}-${entry}
                 COMMAND ${GLSLANG_VALIDATOR} -D -V -S ${stage} -e ${entry}
                         -o ${HLSL_OUT}/${file}-${entry}.spv ${HLSL_OUT}/${file}.hlsl)
        set_tests_properties(gpu-hlsl-${file}-${entry} PROPERTIES FIXTURES_REQUIRED gpu_hlsl_text)
        if(entry MATCHES "^ps_comb")
            add_test(NAME gpu-hlsl-${file}-${entry}-opt-in
                     COMMAND ${GLSLANG_VALIDATOR} -D -DGPU_OPT_IN=1 -V -S ${stage} -e ${entry}
                             -o ${HLSL_OUT}/${file}-${entry}-opt-in.spv ${HLSL_OUT}/${file}.hlsl)
            set_tests_properties(gpu-hlsl-${file}-${entry}-opt-in PROPERTIES FIXTURES_REQUIRED gpu_hlsl_text)
        endif()
    endforeach()
endif()
