cmake_minimum_required(VERSION 3.20)
project(nv2a_window_clip_regression C)
enable_testing()
add_executable(nv2a-window-clip-test nv2a_window_clip_test.c
    ../../src/kernel/nv2a_pb_exec.c
    ../../src/kernel/nv2a_vsh_interp.c
    ../../src/kernel/nv2a_combiner.c
    ../../src/kernel/nv2a_flip_hold.c)
target_include_directories(nv2a-window-clip-test PRIVATE ../../src/kernel ../../src)
if(MSVC)
    target_compile_definitions(nv2a-window-clip-test PRIVATE _CRT_SECURE_NO_WARNINGS)
elseif(NOT WIN32)
    target_link_libraries(nv2a-window-clip-test PRIVATE m pthread)
endif()
add_test(NAME nv2a-window-clip COMMAND nv2a-window-clip-test)
set_tests_properties(nv2a-window-clip PROPERTIES ENVIRONMENT "RECOMP_WINDOW_CLIP=1")
# The switch is read once, so "off" is a run of its own.
add_test(NAME nv2a-window-clip-off COMMAND nv2a-window-clip-test off)
set_tests_properties(nv2a-window-clip-off PROPERTIES ENVIRONMENT "RECOMP_WINDOW_CLIP=0")
