cmake_minimum_required(VERSION 3.20)

# ============================================================================
# YOUR_GAME_NAME - Static Recompilation
#
# This project belongs in its OWN repo, not inside xboxrecomp.
# See "Where Game Work Lives" in xboxrecomp's CONTRIBUTING.md.
#
# Copy this template to your game project root and customize:
#   1. Change the project name below
#   2. Set XBOXRECOMP_DIR to where you cloned xboxrecomp
#   3. Adjust source file lists as you add game-specific code
#   4. Add any game-specific compile definitions or link libraries
# ============================================================================

project(your_game_recomp C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

# Common definitions
add_compile_definitions(
    WIN32_LEAN_AND_MEAN
    NOMINMAX
)

# ── xboxrecomp toolkit ──────────────────────────────────────────
#
# Option A: xboxrecomp as a subdirectory (simplest)
#   Place xboxrecomp/ next to your game project and use a relative path.
#
# Option B: find_package (if you install xboxrecomp system-wide)
#   find_package(xboxrecomp REQUIRED)
#
# Adjust this path to point to your xboxrecomp clone:
# Default: the xboxrecomp/ submodule (your fork, added by
# `py -3 -m tools.new_game DIR --fork URL`), else a sibling ../xboxrecomp clone.
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/xboxrecomp/CMakeLists.txt")
    set(_xbr_default "${CMAKE_CURRENT_SOURCE_DIR}/xboxrecomp")
else()
    set(_xbr_default "${CMAKE_CURRENT_SOURCE_DIR}/../xboxrecomp")
endif()
set(XBOXRECOMP_DIR "${_xbr_default}" CACHE PATH
    "Path to the xboxrecomp toolkit root directory")

# Add xboxrecomp as a subdirectory -- this builds all 6 runtime libraries
# and provides the 'xboxrecomp' umbrella target to link against.
add_subdirectory(${XBOXRECOMP_DIR} ${CMAKE_BINARY_DIR}/xboxrecomp)

# ── Recompiled game executable ──────────────────────────────────

# Collect generated recompiled code.
# The recomp pipeline outputs files into src/recomp/gen/.
# With --split 1000, you get gen_0000.c, gen_0001.c, etc.
# CONFIGURE_DEPENDS so re-running the recompiler picks up added/removed files
# without a manual re-configure. A plain GLOB is evaluated once at configure
# time, so a newly generated file (an extra chunk, recomp_stubs_unresolved.c)
# is silently left out of the build and shows up as unresolved externals.
file(GLOB RECOMP_GEN_SOURCES CONFIGURE_DEPENDS "src/recomp/gen/*.c")

# Core game sources
set(GAME_SOURCES
    src/main.c
    src/recomp_manual.c
    # Add game-specific sources here, e.g.:
    # src/asset_loader.c
    # src/custom_renderer.c
)

# The recomp pipeline also generates a dispatch header and function declarations.
# These are included by the generated .c files:
#   src/recomp/gen/recomp_funcs.h    - extern declarations for all recompiled functions
#   src/recomp/recomp_dispatch.h     - binary search dispatch table
#   src/recomp/gen/recomp_types.h    - register model, ICALL macros, MEM helpers
#                                      (written there by tools.recomp; include it from recomp_manual.c too)

add_executable(${PROJECT_NAME} WIN32
    ${GAME_SOURCES}
    ${RECOMP_GEN_SOURCES}
)

# Link against the xboxrecomp umbrella target (all 6 runtime libraries)
target_link_libraries(${PROJECT_NAME} PRIVATE xboxrecomp)

# Include paths for generated recomp headers
target_include_directories(${PROJECT_NAME} PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/src/recomp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/recomp/gen
    ${XBOXRECOMP_DIR}/include
)

# Windows SDK libraries needed at link time
target_link_libraries(${PROJECT_NAME} PRIVATE
    d3d11
    dxgi
    dxguid
    $<IF:$<BOOL:${MINGW}>,xinput1_4,xinput>   # see src/input/CMakeLists.txt
    winmm
    # Lets the fault handler resolve the host RIP back to the generated
    # function's symbol, i.e. to the guest function that faulted.
    dbghelp
)

# MSVC-specific: large address aware, increase section limit for big generated files
if(MSVC)
    target_link_options(${PROJECT_NAME} PRIVATE
        /LARGEADDRESSAWARE
    )
    # The generated code files can be very large. Increase object file section limit.
    # /MP: compile the generated chunks in parallel. Without it MSBuild runs
    # one cl.exe for the whole target, so a 100+ file recompile uses one core
    # (--parallel only parallelises across projects, not files within one).
    target_compile_options(${PROJECT_NAME} PRIVATE /bigobj /MP)

    # One generated chunk per title tends to hold MSVC's optimiser for hours
    # (2.5 h on one title) while the rest build in minutes. It is the outsized
    # one, so a chunk over XR_OD_RATIO times the median chunk size is built
    # without optimisation (/Od). 0 turns this off.
    # ponytail: size is a proxy for optimiser time; time each chunk if it misfires.
    set(XR_OD_RATIO 2 CACHE STRING "Build gen chunks over N x the median size at /Od (0 = off)")
    if(XR_OD_RATIO GREATER 0 AND RECOMP_GEN_SOURCES)
        set(_xr_sizes "")
        foreach(_f ${RECOMP_GEN_SOURCES})
            file(SIZE "${_f}" _sz)
            list(APPEND _xr_sizes ${_sz})
        endforeach()
        list(SORT _xr_sizes COMPARE NATURAL)
        list(LENGTH _xr_sizes _n)
        math(EXPR _mid "${_n} / 2")
        list(GET _xr_sizes ${_mid} _median)
        math(EXPR _limit "${_median} * ${XR_OD_RATIO}")
        foreach(_f ${RECOMP_GEN_SOURCES})
            file(SIZE "${_f}" _sz)
            if(_sz GREATER _limit)
                get_filename_component(_name "${_f}" NAME)
                message(STATUS "${_name}: ${_sz} bytes, over ${XR_OD_RATIO}x the median: built at /Od")
                set_source_files_properties("${_f}" PROPERTIES COMPILE_OPTIONS /Od)
            endif()
        endforeach()
    endif()
endif()

# recomp.env: this game's RECOMP_* switches, applied by the exe at start.
# recomp.env beside the exe is read first (a copied or shipped build);
# otherwise this folder's copy, so an edit here takes effect on the next run.
target_compile_definitions(${PROJECT_NAME} PRIVATE
    RECOMP_ENV_FILE_DEFAULT="${CMAKE_CURRENT_SOURCE_DIR}/recomp.env")

# ── Game-specific additions ─────────────────────────────────────
#
# Add any game-specific libraries, loaders, or custom renderers below.
# Examples:
#
# # Custom texture loader for your game's format
# target_sources(${PROJECT_NAME} PRIVATE src/texture_loader.c)
#
# # If your game uses RenderWare, you may need a RW bridge layer
# target_sources(${PROJECT_NAME} PRIVATE src/rw_bridge.c)
#
# # Additional compile definitions for debugging
# target_compile_definitions(${PROJECT_NAME} PRIVATE
#     ENABLE_ICALL_TRACE=1
#     VERBOSE_KERNEL_LOG=1
# )
