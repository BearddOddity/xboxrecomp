# Run the built game once and check what it printed. MODE:
#   boot          the guest runs and returns: exit code 0
#   crash         the guest writes where nothing is mapped: the report names the
#                 guest address, the guest function (not on Windows) and the
#                 return address, and the exit code is not 0
#   window, window_crash   the same with the picture window on
set(ENV{RECOMP_GAME_DIR} "${DISC}")
set(ENV{RECOMP_MUTE} 1)
if(MODE MATCHES "window")
    set(ENV{RECOMP_FB_WINDOW} 1)
    set(ENV{SDL_VIDEODRIVER} dummy)     # no display needed (Linux and macOS)
else()
    set(ENV{RECOMP_HEADLESS} 1)
endif()
if(MODE MATCHES "crash")
    set(ENV{TEST_GUEST_CRASH} 1)
endif()

execute_process(COMMAND "${GAME}" RESULT_VARIABLE code OUTPUT_VARIABLE text ERROR_VARIABLE text
                TIMEOUT 50)
if(MODE MATCHES "crash")
    set(want "\\[CRASH\\] Access violation at RIP=0x[0-9A-F]+, fault addr=0x[0-9A-F]+"
             "Xbox VA of fault: 0xC0000000" "\\[esp\\+[0-9]+ *\\] 0x00011008")
    if(NOT CMAKE_HOST_WIN32)    # there the name needs a .pdb, which Release does not make
        list(APPEND want "in guest_writes_nowhere\\+0x")
    endif()
    if(code STREQUAL "0")
        message(SEND_ERROR "exit code 0 from a crash")
    endif()
else()
    set(want "\\[GUEST\\] ran" "Game returned")
    if(NOT code STREQUAL "0")
        message(SEND_ERROR "exit code ${code}")
    endif()
endif()
foreach(line IN LISTS want)
    if(NOT text MATCHES "${line}")
        message(SEND_ERROR "not printed: ${line}")
        set(show 1)
    endif()
endforeach()
if(show)
    message("${text}")
endif()
