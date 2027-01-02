cmake_minimum_required(VERSION 3.20)
project(kernel_dvd_sectors_test C)
# Cross-platform: xbox_NtCreateFile and xbox_NtQueryVolumeInformationFile
# called directly, so it covers the Win32 backend on Windows/Proton and the
# POSIX one elsewhere.
set(CMAKE_C_STANDARD 11)
add_subdirectory(../.. runtime)
add_executable(kernel_dvd_sectors_test test_main.c)
target_include_directories(kernel_dvd_sectors_test PRIVATE ../../src/kernel)
target_link_libraries(kernel_dvd_sectors_test PRIVATE xboxrecomp)
enable_testing()
# The switch is read once, so each setting is a run of its own.
foreach(setting off on)
    add_test(NAME kernel_dvd_sectors_${setting} COMMAND kernel_dvd_sectors_test ${setting})
endforeach()
set_tests_properties(kernel_dvd_sectors_off PROPERTIES ENVIRONMENT "RECOMP_DVD_SECTORS=0")
set_tests_properties(kernel_dvd_sectors_on PROPERTIES ENVIRONMENT "RECOMP_DVD_SECTORS=1")
