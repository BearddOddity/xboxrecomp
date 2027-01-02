cmake_minimum_required(VERSION 3.20)
project(nv2a_depth_replace_regression C)
enable_testing()
add_executable(nv2a-depth-replace-test nv2a_depth_replace_test.c
    ../../src/kernel/nv2a_pb_exec.c
    ../../src/kernel/nv2a_vsh_interp.c
    ../../src/kernel/nv2a_combiner.c
    ../../src/kernel/nv2a_flip_hold.c)
target_include_directories(nv2a-depth-replace-test PRIVATE ../../src/kernel ../../src)
if(MSVC)
    target_compile_definitions(nv2a-depth-replace-test PRIVATE _CRT_SECURE_NO_WARNINGS)
elseif(NOT WIN32)
    target_link_libraries(nv2a-depth-replace-test PRIVATE m pthread)
endif()
add_test(NAME nv2a-depth-replace COMMAND nv2a-depth-replace-test)
set_tests_properties(nv2a-depth-replace PROPERTIES ENVIRONMENT "RECOMP_DEPTH_REPLACE=1")
# The switch is read once, so "off" is a run of its own.
add_test(NAME nv2a-depth-replace-off COMMAND nv2a-depth-replace-test off)
set_tests_properties(nv2a-depth-replace-off PROPERTIES ENVIRONMENT "RECOMP_DEPTH_REPLACE=0")
