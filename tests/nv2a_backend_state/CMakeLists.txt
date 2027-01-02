cmake_minimum_required(VERSION 3.20)
project(nv2a_backend_state_regression C)
enable_testing()
add_executable(nv2a-backend-state-test nv2a_backend_state_test.c
    ../../src/kernel/nv2a_pb_exec.c
    ../../src/kernel/nv2a_vsh_interp.c
    ../../src/kernel/nv2a_combiner.c
    ../../src/kernel/nv2a_flip_hold.c)
target_include_directories(nv2a-backend-state-test PRIVATE ../../src/kernel ../../src)
if(MSVC)
    target_compile_definitions(nv2a-backend-state-test PRIVATE _CRT_SECURE_NO_WARNINGS)
elseif(NOT WIN32)
    target_link_libraries(nv2a-backend-state-test PRIVATE m pthread)
endif()
add_test(NAME nv2a-backend-state COMMAND nv2a-backend-state-test)
# The switches are read once, so "on" is a run of its own.
add_test(NAME nv2a-backend-state-switches COMMAND nv2a-backend-state-test switches)
set_tests_properties(nv2a-backend-state-switches PROPERTIES ENVIRONMENT
    "RECOMP_LOGIC_OP=1;RECOMP_WINDOW_CLIP=1;RECOMP_TEXEL_KILL=1;RECOMP_DEPTH_REPLACE=1")
