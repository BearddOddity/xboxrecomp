cmake_minimum_required(VERSION 3.20)
project(nv2a_backend_pipeline_regression C)
enable_testing()
add_executable(nv2a-backend-pipeline-test nv2a_backend_pipeline_test.c
    ../../src/kernel/nv2a_pb_exec.c
    ../../src/kernel/nv2a_vsh_interp.c
    ../../src/kernel/nv2a_combiner.c
    ../../src/kernel/nv2a_flip_hold.c)
target_include_directories(nv2a-backend-pipeline-test PRIVATE ../../src/kernel ../../src)
if(MSVC)
    target_compile_definitions(nv2a-backend-pipeline-test PRIVATE _CRT_SECURE_NO_WARNINGS)
elseif(NOT WIN32)
    target_link_libraries(nv2a-backend-pipeline-test PRIVATE m pthread)
endif()
add_test(NAME nv2a-backend-pipeline COMMAND nv2a-backend-pipeline-test)
# Strips handed to draw_vp follow RECOMP_STRIP_ALT_WINDING as the CPU route does:
# the same test checks the plain order above and the swapped one here.
add_test(NAME nv2a-backend-pipeline-strip-winding COMMAND nv2a-backend-pipeline-test)
set_tests_properties(nv2a-backend-pipeline-strip-winding PROPERTIES ENVIRONMENT "RECOMP_STRIP_ALT_WINDING=1")
