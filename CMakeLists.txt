cmake_minimum_required(VERSION 3.20)
# Director Mode: an FH2 Mod Platform mod. SPEC.txt (J:\FH2_DEV\_scratch\director\spec) says
# what every file does and who owns it. Build with scripts/build.sh, or:
#   cmake -G Ninja -S . -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-w64-x86_64.cmake
#   cmake --build build
# -DDIRECTOR_TESTS=ON adds the four tests (SPEC 15) and a test-only export in the DLL: never drop that build.
project(DirectorMode VERSION 0.3.10 LANGUAGES C CXX RC)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()
if(NOT WIN32)
    message(FATAL_ERROR "Director Mode targets Windows: use -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-w64-x86_64.cmake")
endif()
if(MSVC)
    message(FATAL_ERROR "Build with llvm-mingw (clang): Director Mode relies on its MSVC-style SEH and GNU extensions.")
endif()

option(DIRECTOR_TESTS "Build the offline tests (and the DLL's test-only export)" OFF)

add_compile_definitions(DM_VERSION="${PROJECT_VERSION}" _WIN32_WINNT=0x0A00 WIN32_LEAN_AND_MEAN NOMINMAX)
# The compilers' options only (the resource compiler is given the definitions alone).
add_compile_options("$<$<COMPILE_LANGUAGE:C,CXX>:-Wall;-Wextra;-Wno-missing-field-initializers;-fms-extensions>")
add_compile_options("$<$<AND:$<CONFIG:Release>,$<COMPILE_LANGUAGE:C,CXX>>:-O2>")
add_link_options(-static)

# include/vista holds vista_shots.h, copied unchanged from Vista (J:\FH2_DEV\Vista\include): its Vista.Shots interface.
set(DM_INCLUDE ${CMAKE_SOURCE_DIR}/include/platform ${CMAKE_SOURCE_DIR}/include/vista ${CMAKE_SOURCE_DIR}/src)

# ---- the mod ----------------------------------------------------------------------------------------------------
# One DLL from its sources (SPEC 2) and its version information (src/version.rc, from project VERSION). The
# hook modules (src/hooks/*.inc) are included by ops.cpp; hooks/memory.inc and hooks/sites.inc by gate.cpp too.
configure_file(cmake/version.h.in ${CMAKE_BINARY_DIR}/generated/dm_version.h)
set(DM_SOURCES
    src/main.cpp
    src/adapter.cpp
    src/ops.cpp
    src/restore.cpp
    src/gate.cpp
    src/input.cpp
    src/store.cpp
    src/camera.cpp
    src/shot.cpp
    src/recipes.cpp
    src/scene.cpp
    src/saved.cpp
    src/lens.cpp
    src/notes.cpp
    src/takefile.cpp
    src/takes.cpp
    src/takecam.cpp
    src/ui.cpp)
add_library(DirectorMode SHARED ${DM_SOURCES} src/version.rc)
target_include_directories(DirectorMode PRIVATE ${DM_INCLUDE} ${CMAKE_BINARY_DIR}/generated)
target_link_libraries(DirectorMode PRIVATE user32)
set_target_properties(DirectorMode PROPERTIES OUTPUT_NAME DirectorMode PREFIX "")
if(DIRECTOR_TESTS)
    target_compile_definitions(DirectorMode PRIVATE DIRECTOR_TEST_EXPORTS=1)
endif()

# ---- the tests (SPEC 15) ------------------------------------------------------------------------------------------
if(DIRECTOR_TESTS)
    # The shared header on its own: it must compile with nothing before it.
    add_library(header_check OBJECT tests/header_check.cpp)
    target_include_directories(header_check PRIVATE ${DM_INCLUDE})

    # (a) the put-back ledger against the fake platform and the fake game.
    add_executable(restore_test src/restore.cpp tests/fake_game.cpp tests/restore_test.cpp)
    target_include_directories(restore_test PRIVATE ${DM_INCLUDE} ${CMAKE_SOURCE_DIR}/tests)
    target_link_libraries(restore_test PRIVATE user32)

    # (b) every screen's FH2HudState, built without a game.
    add_executable(ui_test src/ui.cpp src/scene.cpp tests/ui_stubs.cpp tests/ui_test.cpp)
    target_include_directories(ui_test PRIVATE ${DM_INCLUDE} ${CMAKE_SOURCE_DIR}/tests)
    target_link_libraries(ui_test PRIVATE user32)

    # (c) the evaluator, the shot, undo and the recipes.
    add_executable(shot_test src/camera.cpp src/shot.cpp src/recipes.cpp src/lens.cpp tests/shot_stubs.cpp
                             tests/shot_test.cpp)
    target_include_directories(shot_test PRIVATE ${DM_INCLUDE} ${CMAKE_SOURCE_DIR}/tests)
    target_link_libraries(shot_test PRIVATE user32)

    # (c3) 1.0 TAKES: the take's files (the encoder against reference packets, the .fcx and the cinematic), written to
    # a folder for _scratch\camprobe\spec\work\carrec\scripts\p9check.py.
    add_executable(takefile_test src/takefile.cpp tests/takefile_test.cpp)
    target_include_directories(takefile_test PRIVATE ${DM_INCLUDE} ${CMAKE_SOURCE_DIR}/tests)

    # (c4) TAKES: the recorder, a take from start to end, the tab's buttons and the kept takes against a fake game
    # (the probe's keys with Probe=1 too).
    add_executable(takes_test src/takes.cpp src/takefile.cpp src/takecam.cpp tests/takes_test.cpp)
    target_include_directories(takes_test PRIVATE ${DM_INCLUDE} ${CMAKE_SOURCE_DIR}/tests)
    target_compile_definitions(takes_test PRIVATE DM_TAKES_TEST=1)
    target_link_libraries(takes_test PRIVATE user32)

    # (c6) 0.3.0: the cameras of TAKES over a driven path, with the real evaluator for YOUR SHOT.
    add_executable(takecam_test src/takecam.cpp src/camera.cpp src/shot.cpp src/recipes.cpp tests/shot_stubs.cpp
                                tests/takecam_test.cpp)
    target_include_directories(takecam_test PRIVATE ${DM_INCLUDE} ${CMAKE_SOURCE_DIR}/tests)
    target_link_libraries(takecam_test PRIVATE user32)

    # (c2) input.cpp's taps, holds and presses on their own (the pad given; nothing may be held on the keyboard).
    add_executable(input_test src/input.cpp tests/input_test.cpp)
    target_include_directories(input_test PRIVATE ${DM_INCLUDE} ${CMAKE_SOURCE_DIR}/tests)
    target_link_libraries(input_test PRIVATE user32)

    # (c5) 0.2.4: the Key lines of work.txt and of the slot files, with each key's motion (store.cpp alone). Slot files
    # named on its command line are read as well (copies of real ones: it only reads them).
    add_executable(store_test src/store.cpp tests/store_test.cpp)
    target_include_directories(store_test PRIVATE ${DM_INCLUDE} ${CMAKE_SOURCE_DIR}/tests)
    target_link_libraries(store_test PRIVATE user32)

    # (d) the real exe mapped, every site checked, the mod started against the real platform DLL. It runs as
    # azimuth.exe in a folder laid out like an install (tests/run_harness.sh).
    add_executable(harness tests/exe_harness.cpp)
    target_include_directories(harness PRIVATE ${DM_INCLUDE} ${CMAKE_SOURCE_DIR}/tests)
    target_link_libraries(harness PRIVATE user32)
    set_target_properties(harness PROPERTIES OUTPUT_NAME azimuth)
    # The harness's stand-in for FH2MP.dll (DM_HARNESS_ONLINE: run_harness.sh puts it in fh2-mods to make it online).
    add_library(fake_fh2mp SHARED tests/fake_fh2mp.c)
    set_target_properties(fake_fh2mp PROPERTIES OUTPUT_NAME FH2MP PREFIX "")

    enable_testing()
    add_test(NAME restore_test COMMAND restore_test "${CMAKE_BINARY_DIR}/restore_test.log")
    add_test(NAME ui_test COMMAND ui_test)
    add_test(NAME shot_test COMMAND shot_test)
    add_test(NAME input_test COMMAND input_test)
    add_test(NAME store_test COMMAND store_test)
    add_test(NAME takefile_test COMMAND takefile_test)
    add_test(NAME takes_test COMMAND takes_test)
    add_test(NAME takecam_test COMMAND takecam_test)
    add_custom_target(check
        COMMAND restore_test "${CMAKE_BINARY_DIR}/restore_test.log"
        COMMAND ui_test
        COMMAND shot_test
        DEPENDS restore_test ui_test shot_test
        WORKING_DIRECTORY "${CMAKE_BINARY_DIR}" USES_TERMINAL)
endif()
