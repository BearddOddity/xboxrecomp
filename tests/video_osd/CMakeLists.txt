cmake_minimum_required(VERSION 3.20)
project(video_osd_regression C)
set(CMAKE_C_STANDARD 11)
enable_testing()
# osd.c with the host clock; on POSIX the Win32 primitives it locks with.
set(OSD_SOURCES osd_test.c ../../src/video/osd.c ../../src/platform/host_time.c)
if(NOT WIN32)
    list(APPEND OSD_SOURCES ../../src/platform/win32_compat.c
                            ../../src/platform/recomp_exit_hook.c)
endif()
add_executable(video-osd-test ${OSD_SOURCES})
target_include_directories(video-osd-test PRIVATE
    ../../src/video ../../src ../../src/platform)
if(NOT WIN32)
    find_package(Threads REQUIRED)
    target_link_libraries(video-osd-test PRIVATE Threads::Threads m)
endif()
add_test(NAME video-osd COMMAND video-osd-test)
