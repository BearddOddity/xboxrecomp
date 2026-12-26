cmake_minimum_required(VERSION 3.20)
project(new_game_template_test C)
# templates/new-game as every new game gets it, its own CMakeLists.txt and
# main.c, built on this host around a guest of a few lines. Cross-platform.
set(CMAKE_C_STANDARD 11)
get_filename_component(_root ../.. ABSOLUTE)
set(XBOXRECOMP_DIR ${_root} CACHE PATH "the toolkit under test" FORCE)

set(GAME ${CMAKE_CURRENT_BINARY_DIR}/game)
file(COPY ${XBOXRECOMP_DIR}/templates/new-game/ DESTINATION ${GAME})
file(COPY ${XBOXRECOMP_DIR}/templates/runtime/recomp_types.h DESTINATION ${GAME}/src/recomp/gen)
configure_file(guest.c ${GAME}/src/recomp/gen/recomp_0000.c COPYONLY)
# A function written by hand, as its comments say to: an argument, the answer in
# eax and a `ret 4`. The generated code has to see the same registers.
file(APPEND ${GAME}/src/recomp_manual.c "
void sub_00012000(void)
{
    g_eax = MEM32(g_esp + 4) + 1;
    g_esp += 8;
}
")
# In slow_chunks.txt: the list is read, and its flag is one this compiler takes.
file(WRITE ${GAME}/slow_chunks.txt "# comment\nrecomp_0000.c\n")
# A disc extracted with a capital D, which only Windows and macOS take for default.xbe.
configure_file(${XBOXRECOMP_DIR}/tools/conformance/test.xbe
               ${CMAKE_CURRENT_BINARY_DIR}/disc/Default.xbe COPYONLY)
add_subdirectory(${GAME} ${CMAKE_CURRENT_BINARY_DIR}/game-build)

enable_testing()
set(modes boot crash_write crash_gpu crash_divide crash_host crash_esp
          window window_crash_write)
if(NOT CMAKE_CROSSCOMPILING)    # wine leaves a full stack no room for a report
    list(APPEND modes crash_stack window_crash_stack)
endif()
foreach(mode IN LISTS modes)
    add_test(NAME new_game_template_${mode}
             COMMAND ${CMAKE_COMMAND} -DMODE=${mode} -DWINDOWS_GAME=${WIN32} -DMINGW_GAME=${MINGW}
                     -DPROCESSOR=${CMAKE_SYSTEM_PROCESSOR}
                     -DGAME=$<TARGET_FILE:your_game_recomp>
                     "-DRUNNER=${CMAKE_CROSSCOMPILING_EMULATOR}"
                     -DDISC=${CMAKE_CURRENT_BINARY_DIR}/disc
                     -P ${CMAKE_CURRENT_SOURCE_DIR}/run.cmake)
    set_tests_properties(new_game_template_${mode} PROPERTIES TIMEOUT 60)
endforeach()
