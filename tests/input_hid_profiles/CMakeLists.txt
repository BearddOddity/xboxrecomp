cmake_minimum_required(VERSION 3.20)
project(input_hid_profiles_test C)
# RECOMP_HID's profile parser. Plain C, so it runs on every host even though
# the HID fallback itself is Windows-only.
set(CMAKE_C_STANDARD 11)
add_executable(input_hid_profiles_test test_main.c
               ../../src/input/hid_profiles.c)
target_include_directories(input_hid_profiles_test PRIVATE ../../src/input)
enable_testing()
add_test(NAME input_hid_profiles_test COMMAND input_hid_profiles_test)
