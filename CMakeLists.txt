cmake_minimum_required(VERSION 3.25)

# Which Windows the program is built for: x64, or ARM64 (the arm64-* presets). Where it is built on a PC of the other
# kind (ARM64 on x64: the build box's way), the build is a cross-build: the tools of Qt's that it runs while it builds
# are the x64 Qt's (its host, QT_HOST_PATH), and its own such tool comes from an x64 build of the same sources
# (QKVM_HOST_TOOLS, below).
set(QKVM_ARCH "x64" CACHE STRING "The Windows it is built for: x64 or arm64")
set_property(CACHE QKVM_ARCH PROPERTY STRINGS x64 arm64)
if(NOT QKVM_ARCH MATCHES "^(x64|arm64)$")
    message(FATAL_ERROR "QKVM_ARCH is x64 or arm64, not ${QKVM_ARCH}.")
endif()

# Where Qt is on this PC: tools/fetch_qt.ps1 writes it into local.cmake, which git does not keep (QKVM_QT_DIR for x64,
# QKVM_QT_DIR_ARM64 for ARM64; an ARM64 build on an x64 PC needs both). The libraries of others an ARM64 build links
# are in .deps/arm64, or where local.cmake says (QKVM_DEPS_ARM64).
include("${CMAKE_CURRENT_LIST_DIR}/local.cmake" OPTIONAL)
if(NOT DEFINED QKVM_QT_DIR OR NOT EXISTS "${QKVM_QT_DIR}/lib/cmake/Qt6/Qt6Config.cmake")
    message(FATAL_ERROR "Qt is not known on this PC yet. Run tools/fetch_qt.ps1 (README.md, Building).")
endif()
if(QKVM_ARCH STREQUAL "arm64")
    if(NOT DEFINED QKVM_QT_DIR_ARM64 OR NOT EXISTS "${QKVM_QT_DIR_ARM64}/lib/cmake/Qt6/Qt6Config.cmake")
        message(FATAL_ERROR "Qt for ARM64 is not known on this PC yet. Run tools/fetch_qt.ps1 -Arch arm64.")
    endif()
    if(NOT DEFINED QKVM_DEPS_ARM64)
        set(QKVM_DEPS_ARM64 "${CMAKE_CURRENT_LIST_DIR}/.deps/arm64")
    endif()
    if(NOT "$ENV{PROCESSOR_ARCHITECTURE}" STREQUAL "ARM64")
        set(CMAKE_SYSTEM_NAME Windows)
        set(CMAKE_SYSTEM_VERSION 10.0)
        set(CMAKE_SYSTEM_PROCESSOR ARM64)
    endif()
    # (Qt for ARM64 is itself cross-built, and says it needs its host's Qt whatever PC it is used on.)
    set(QT_HOST_PATH "${QKVM_QT_DIR}" CACHE PATH "The x64 Qt, whose tools an ARM64 build runs")
    set(QKVM_QT_DIR "${QKVM_QT_DIR_ARM64}")
    set(QKVM_FFMPEG_DIR "${QKVM_DEPS_ARM64}/ffmpeg")
else()
    set(QKVM_FFMPEG_DIR "${CMAKE_CURRENT_LIST_DIR}/.deps/ffmpeg")
endif()
list(PREPEND CMAKE_PREFIX_PATH "${QKVM_QT_DIR}")

if(QKVM_ARCH STREQUAL "arm64" AND NOT EXISTS "${QKVM_FFMPEG_DIR}/lib/avcodec.lib")
    message(FATAL_ERROR "FFmpeg for ARM64 is not in ${QKVM_DEPS_ARM64} yet. Run tools/build_ffmpeg.ps1 -Arch arm64.")
endif()
if(NOT EXISTS "${QKVM_FFMPEG_DIR}/lib/avcodec.lib")
    message(FATAL_ERROR "FFmpeg is not in .deps yet. Run tools/build_ffmpeg.ps1 (the project's own, which a release is "
        "built with), or tools/fetch_ffmpeg.ps1 (a development build with encoders for tools/make_testdata.ps1).")
endif()

# Every kind of build keeps its debug information in a file of its own: a release is handed out without
# it, and a crash in one can still be read.
set(CMAKE_MSVC_DEBUG_INFORMATION_FORMAT ProgramDatabase)

project(QkvmDesktop VERSION 0.5.0 LANGUAGES CXX)

if(NOT MSVC OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8 OR NOT MSVC_CXX_ARCHITECTURE_ID MATCHES "^(x64|ARM64)$")
    message(FATAL_ERROR "QKVM Desktop is built for Windows x64 and ARM64 with Microsoft's compiler, and for nothing "
        "else yet.")
endif()
# What the compiler on the path makes is what this build is for: a folder of an ARM64 preset filled with x64 programs
# (or the other way round) passes for what it is not.
string(TOLOWER "${MSVC_CXX_ARCHITECTURE_ID}" qkvm_compiler_makes)
if(NOT qkvm_compiler_makes STREQUAL QKVM_ARCH)
    message(FATAL_ERROR "This build is for ${QKVM_ARCH}, and the compiler on the path makes ${MSVC_CXX_ARCHITECTURE_ID} "
        "programs: start the build's environment for ${QKVM_ARCH} (tools/common.ps1, Enter-BuildEnvironment -Arch "
        "${QKVM_ARCH}).")
endif()
# The tools this build runs while it builds (qkvm-make-jetkvm-layouts, core/CMakeLists.txt), which a cross-build cannot
# run as it makes them: an x64 build's of the same sources (cmake --build --preset debug --target <tool>).
if(CMAKE_CROSSCOMPILING)
    set(QKVM_HOST_TOOLS "${CMAKE_SOURCE_DIR}/build/debug/bin" CACHE PATH
        "Where an x64 build of these sources keeps its programs, for the tools a cross-build runs")
endif()
# Where the tests find the files of the source tree they read (QKVM_TESTDATA and the like name them by their full
# path): the source folder, unless the tests are to run on another PC that holds the tree in another folder (an ARM64
# build made on the build box and run on Windows on ARM). Every program's definitions that name the source folder are
# then made to name that one instead, at the end of this file.
set(QKVM_TEST_FILES "${CMAKE_SOURCE_DIR}" CACHE PATH "Where the tests are to find the source tree's files")

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
# Every program lands in one folder, so that one search path serves them all.
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
# QML modules are laid out as they are imported (qml/Qkvm for "import Qkvm"), which is where qmllint looks.
set(QT_QML_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/qml")

# Only LGPL modules of Qt (DESIGN.md section 9). Before adding one, look up its licence in Qt's list.
find_package(Qt6 6.12 REQUIRED COMPONENTS Core Gui Network Qml Quick QuickTemplates2 Svg Test WebSockets)
qt_standard_project_setup(REQUIRES 6.12)

# What every target of our own is built with. Other people's headers are not held to it: the compiler
# is told they are external.
add_library(qkvm_build INTERFACE)
target_compile_options(qkvm_build INTERFACE /W4 /WX /permissive- /utf-8 /sdl /guard:cf)
target_compile_definitions(qkvm_build INTERFACE
    NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE
    # A string that becomes a QString says in which encoding, and nothing that Qt has deprecated is used.
    QT_NO_CAST_FROM_ASCII QT_NO_CAST_TO_ASCII QT_NO_URL_CAST_FROM_STRING QT_NO_NARROWING_CONVERSIONS_IN_CONNECT
    QT_DISABLE_DEPRECATED_UP_TO=0x060C00
)
# A release names its symbols by their file name alone (/PDBALTPATH:%_PDB%, which the linker reads as that name),
# and the source paths it keeps (__FILE__ and std::source_location, which C++/WinRT's errors carry) begin below the
# source folder (/d1trimfile:): the folder it was built in stays out of what is handed out.
file(TO_NATIVE_PATH "${CMAKE_SOURCE_DIR}" qkvm_source_folder)
target_compile_options(qkvm_build INTERFACE "$<$<CONFIG:Release>:/d1trimfile:${qkvm_source_folder}>")
set(qkvm_release_link /DEBUG /OPT:REF /OPT:ICF /INCREMENTAL:NO /CETCOMPAT /PDBALTPATH:%_PDB%)
if(QKVM_ARCH STREQUAL "arm64")
    # (The shadow stack /CETCOMPAT marks a program fit for is Intel's and AMD's: the linker refuses it for ARM64.)
    list(REMOVE_ITEM qkvm_release_link /CETCOMPAT)
    # ARM64's own guard of returns is the compiler's, in every configuration: each function of our own signs its
    # return address with the processor's pointer authentication as it begins, and checks it before it returns: Windows
    # ends a program whose return address was overwritten on its stack (seen on the ARM test PC, where Windows turns it
    # on for every program by default; base/tests/test_guarded_returns.cpp). On a processor without it those
    # instructions do nothing.
    target_compile_options(qkvm_build INTERFACE /guard:signret)
endif()
target_link_options(qkvm_build INTERFACE
    /guard:cf
    "$<$<CONFIG:Release>:${qkvm_release_link}>"
)

# The sanitizer goes to everything that is compiled here, the files Qt generates for a QML module
# among them: the linker refuses to join code that was built with it to code that was not.
option(QKVM_ASAN "Build with the address sanitizer" OFF)
if(QKVM_ASAN)
    add_compile_options(/fsanitize=address)
endif()

# libFuzzer's targets of the readers of what devices and servers send (DESIGN.md section 8), in a build of their own:
# the fuzz preset, the address sanitizer's with QKVM_FUZZ, which the gate builds and runs for a bounded time
# (tools/fuzz.ps1). No ordinary preset builds them. What any of them ever found is a test of every preset
# (test_core_fuzz_found), its input written as bytes in the source.
option(QKVM_FUZZ "Build libFuzzer's targets of the readers of what devices send" OFF)
if(QKVM_FUZZ AND NOT QKVM_ASAN)
    message(FATAL_ERROR "libFuzzer's targets are built with the address sanitizer: configure the fuzz preset.")
endif()
# The proof that each fuzz target reaches deep into its reader (base/include/qkvm/base/fuzz_promise.h, reached): built
# with it, every harness ends the run where its reader read an input to the deep state the harness names, so that
# tools/fuzz.ps1 -Canary sees each find its own within its bounded run. Its own preset (fuzz-canary) and folder: the
# gate's fuzz targets (the fuzz preset) never have it.
option(QKVM_FUZZ_CANARY "Build the fuzz targets with their canaries" OFF)
if(QKVM_FUZZ_CANARY AND NOT QKVM_FUZZ)
    message(FATAL_ERROR "The canaries are the fuzz targets': configure the fuzz-canary preset.")
endif()
# One fuzz target, `name`: its harness and the readers it reads with, compiled into it again so that libFuzzer sees
# which of their branches an input takes; with the standard library's hardening, as the program's readers have it,
# where a check that fails ends in abort(), which libFuzzer hears and keeps the input of (the library's own way out
# ends a program past anybody's hearing). MAX_LEN: the longest input it is given; MALLOC_MB: the most one allocation
# may ask for, in MB, beyond which libFuzzer counts it a finding; SEEDS: the folder of its seeds, as the seed maker
# (core/fuzz/make_seeds.cpp) names it. Noted for tools/fuzz.ps1 in fuzzers.txt of the build.
function(qkvm_add_fuzzer name)
    cmake_parse_arguments(PARSE_ARGV 1 arg "" "MAX_LEN;MALLOC_MB;SEEDS" "SOURCES;LIBRARIES;INCLUDES;DEFINITIONS")
    if(NOT arg_MAX_LEN OR NOT arg_MALLOC_MB OR NOT arg_SEEDS)
        message(FATAL_ERROR "The fuzz target ${name} says no MAX_LEN, MALLOC_MB or SEEDS.")
    endif()
    add_executable(${name} ${arg_SOURCES})
    target_compile_options(${name} PRIVATE /fsanitize=fuzzer)
    target_compile_definitions(${name} PRIVATE _MSVC_STL_HARDENING=1 _MSVC_STL_USE_ABORT_AS_DOOM_FUNCTION=1
        ${arg_DEFINITIONS} $<$<BOOL:${QKVM_FUZZ_CANARY}>:QKVM_FUZZ_CANARY=1>)
    target_include_directories(${name} PRIVATE ${arg_INCLUDES})
    target_link_libraries(${name} PRIVATE qkvm_build qkvm_base ${arg_LIBRARIES})
    set_target_properties(${name} PROPERTIES AUTOMOC OFF AUTOUIC OFF AUTORCC OFF)
    set_property(GLOBAL APPEND PROPERTY QKVM_FUZZERS "${name}")
    set_property(GLOBAL APPEND PROPERTY QKVM_FUZZ_LINES "${name}|$<TARGET_FILE:${name}>|${arg_MAX_LEN}|${arg_MALLOC_MB}|${arg_SEEDS}")
endfunction()

# Every program is linked whole, in every build. Microsoft's linker, left to patch a program in place
# (which is what it does by itself wherever a build keeps its symbols), has put a test together from
# a library that had just changed and left the old code in it: the test then passed on the code of
# the build before. Found on 2026-10-09 by planting a mistake that a test should have caught, and
# did catch once its program was linked anew.
add_link_options(/INCREMENTAL:NO)

# The C++ that Qt writes from a module's QML files is compiled with our switches, and one of them trips
# inside Qt's own headers there: "unreachable code", which the optimiser finds after the headers were
# read and so does not know to be somebody else's. For those files only it is off.
function(qkvm_spare_generated_qml target)
    get_target_property(sources ${target} SOURCES)
    foreach(source IN LISTS sources)
        if(source MATCHES "/\.rcc/qmlcache/")
            set_source_files_properties("${source}" PROPERTIES COMPILE_OPTIONS "/wd4702")
        endif()
    endforeach()
endfunction()

enable_testing()

# Every test program fails quietly and at once (base/tests/quiet_failures.cpp): a failed check of the standard
# library, an assert, an abort or a crash ends it with its words on stderr, and never with a window that waits
# for a click (one did, on the owner's screen; a gate left to itself would have waited there until CTest's limit).
# Its objects go into each program whole: a static library's would be left out, as nothing calls into them.
add_library(qkvm_test_quiet OBJECT base/tests/quiet_failures.cpp)
target_link_libraries(qkvm_test_quiet PRIVATE qkvm_build)
set_target_properties(qkvm_test_quiet PROPERTIES AUTOMOC OFF AUTOUIC OFF AUTORCC OFF)
# The same for a test program that carries the C library in it (the installer's own test), which cannot be
# joined to code built for the library's DLL.
add_library(qkvm_test_quiet_static OBJECT base/tests/quiet_failures.cpp)
target_link_libraries(qkvm_test_quiet_static PRIVATE qkvm_build)
set_target_properties(qkvm_test_quiet_static PROPERTIES AUTOMOC OFF AUTOUIC OFF AUTORCC OFF
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# What program each test runs (CMake keeps no property of a test's command that can be read back, in 3.31):
# noted beside every add_test, by qkvm_add_test itself or by hand, and looked at below. NOTHING: not a program of ours.
function(qkvm_test_runs test program)
    set_property(GLOBAL APPEND PROPERTY QKVM_TEST_RUNS "${test}=${program}")
endfunction()

# A test is one program on Qt Test, run by ctest with Qt's and FFmpeg's DLLs where Windows looks for them.
# Qt Test on Windows writes to the debugger alone when no console is attached, which is how ctest and
# every script run it: it is told to write where it can be read.
# A test that has not ended after four minutes is taken to hang, unless it names its own time
# (TIMEOUT, in seconds): one that is slow on a slow day is not one that hangs. (Two minutes until gate d050g12, on a
# VM whose disk stood still for up to two seconds at a time. The limits by name are held to the same: each at least 57%
# above the worst time seen in a gate, as the screens programs' in ui/CMakeLists.txt.)
function(qkvm_add_test name)
    cmake_parse_arguments(PARSE_ARGV 1 arg "" "TIMEOUT" "SOURCES;LIBRARIES")
    if(NOT arg_TIMEOUT)
        set(arg_TIMEOUT 240)
    endif()
    qt_add_executable(${name} ${arg_SOURCES})
    target_link_libraries(${name} PRIVATE qkvm_build qkvm_test_quiet Qt6::Test ${arg_LIBRARIES})
    add_test(NAME ${name} COMMAND ${name})
    qkvm_test_runs(${name} ${name})
    set_tests_properties(${name} PROPERTIES
        ENVIRONMENT "QT_FORCE_STDERR_LOGGING=1"
        ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:${QKVM_QT_DIR}/bin;PATH=path_list_prepend:${QKVM_FFMPEG_DIR}/bin"
        TIMEOUT ${arg_TIMEOUT}
    )
endfunction()

# The review follow-up guards, as a test of every build (L-3): they read the limits CTest applies in
# this configuration, which no reading of the CMake files can tell. The line below is held letter for
# letter by the guards, and its -BuildDir, from CTest's list, by them and by the gate's margin step to
# this build's folder (tools/test_time_margins.ps1).
find_program(QKVM_PWSH NAMES pwsh REQUIRED)
add_test(NAME test_review_guards
    COMMAND "${QKVM_PWSH}" -NoProfile -File "${CMAKE_CURRENT_SOURCE_DIR}/tools/test_review_guards.ps1"
        -BuildDir "${CMAKE_BINARY_DIR}" -Config "$<CONFIG>" -Ctest "${CMAKE_CTEST_COMMAND}")
set_tests_properties(test_review_guards PROPERTIES TIMEOUT 120)
qkvm_test_runs(test_review_guards NOTHING) # (PowerShell's)
# And the guards as the gate runs them (tools/test_review_guards_as_gate.ps1): tools/check.ps1's own step, under the
# strict mode its common.ps1 sets, which the line above does not run them under (gate box31, 2026-11-28, stopped at a
# property strict mode refuses, which every build's own run had passed). Held letter for letter by the guards too.
# (Its limit measured: some 32 s on x64, 53 to 65 s on ARM64 beside three other programs, where 60 ended it once.)
add_test(NAME test_review_guards_as_gate
    COMMAND "${QKVM_PWSH}" -NoProfile -NonInteractive -File "${CMAKE_CURRENT_SOURCE_DIR}/tools/test_review_guards_as_gate.ps1")
set_tests_properties(test_review_guards_as_gate PROPERTIES TIMEOUT 120)
qkvm_test_runs(test_review_guards_as_gate NOTHING) # (PowerShell's)
# The joint test's check of the test wall by the web's own checker (tools/joint_conformance.ps1, release step 0), with a
# made-up checker: only its exit 0 lets a release go on, and the token is never on a command line or kept.
add_test(NAME test_joint_conformance
    COMMAND "${QKVM_PWSH}" -NoProfile -NonInteractive -File "${CMAKE_CURRENT_SOURCE_DIR}/tools/test_joint_conformance.ps1")
set_tests_properties(test_joint_conformance PROPERTIES TIMEOUT 120)
qkvm_test_runs(test_joint_conformance NOTHING) # (PowerShell's)
# A release's SBOM (tools/release_sbom.ps1, which tools/release_files.ps1 runs), of made-up release files: every shipped
# file of its part by its SHA-256, the versions the build record names, and what it refuses.
add_test(NAME test_release_sbom
    COMMAND "${QKVM_PWSH}" -NoProfile -NonInteractive -File "${CMAKE_CURRENT_SOURCE_DIR}/tools/test_release_sbom.ps1")
set_tests_properties(test_release_sbom PROPERTIES TIMEOUT 120)
qkvm_test_runs(test_release_sbom NOTHING) # (PowerShell's)

# The VM scripts' helpers, as a VM runs them (tools/test_vm_scripts.ps1): the upgrade step's, in Windows PowerShell 5.1
# under strict mode, on none, one and several of what each finds, and the titles its steps expect, nothing of its guard
# or steps run; and the setup suite's safeguards, its functions and step 15's own statements run in child Windows
# PowerShells against made-up folders, files and processes of their own (PING.EXE to 127.0.0.1), never a setup.
find_program(QKVM_WINDOWS_POWERSHELL NAMES powershell REQUIRED)
add_test(NAME test_vm_scripts
    COMMAND "${QKVM_WINDOWS_POWERSHELL}" -NoProfile -ExecutionPolicy Bypass -File
        "${CMAKE_CURRENT_SOURCE_DIR}/tools/test_vm_scripts.ps1")
# (Some 40 s on the box. A child of it that hangs is ended past 180 s, with words: 420 is room for one that does, and
# for the rest of it under load.)
set_tests_properties(test_vm_scripts PROPERTIES TIMEOUT 420)
qkvm_test_runs(test_vm_scripts NOTHING) # (Windows PowerShell's)

# Approved C++ receiver, built from the pinned sources by tools/fetch_webrtc.ps1.
# Only its C ABI crosses the DLL boundary, including in debug and sanitizer builds.
if(QKVM_ARCH STREQUAL "arm64")
    set(QKVM_WEBRTC_DIR "${QKVM_DEPS_ARM64}/webrtc/install")
else()
    set(QKVM_WEBRTC_DIR "${CMAKE_CURRENT_SOURCE_DIR}/.deps/webrtc-trial/install")
endif()
if(NOT EXISTS "${QKVM_WEBRTC_DIR}/lib/datachannel.lib" OR NOT EXISTS "${QKVM_WEBRTC_DIR}/bin/datachannel.dll")
    message(FATAL_ERROR "Native WebRTC is missing. Run tools/fetch_webrtc.ps1 (README.md, Building), with -Arch arm64 "
        "for ARM64.")
endif()
add_library(qkvm_webrtc SHARED IMPORTED GLOBAL)
set_target_properties(qkvm_webrtc PROPERTIES
    IMPORTED_IMPLIB "${QKVM_WEBRTC_DIR}/lib/datachannel.lib"
    IMPORTED_LOCATION "${QKVM_WEBRTC_DIR}/bin/datachannel.dll"
    INTERFACE_INCLUDE_DIRECTORIES "${QKVM_WEBRTC_DIR}/include")
# Every executable lands here. A dependency DLL beside it is also found when it is launched
# outside tools/run.ps1; Qt and FFmpeg retain their existing development launch setup.
file(MAKE_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}")
configure_file("${QKVM_WEBRTC_DIR}/bin/datachannel.dll" "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/datachannel.dll" COPYONLY)

add_subdirectory(base)
add_subdirectory(engine)
add_subdirectory(input)
add_subdirectory(bmc)
add_subdirectory(amt)
add_subdirectory(rfb)
add_subdirectory(core)
add_subdirectory(bench)
add_subdirectory(ui)

# Every fuzz target, its seeds made (by the seed maker, from the tests' own inputs: no seed is a file in the sources),
# and the list tools/fuzz.ps1 runs them by: one line each, "name|program|longest input|most MB at once|seeds".
if(QKVM_FUZZ)
    get_property(qkvm_fuzzers GLOBAL PROPERTY QKVM_FUZZERS)
    get_property(qkvm_fuzz_lines GLOBAL PROPERTY QKVM_FUZZ_LINES)
    list(JOIN qkvm_fuzz_lines "\n" qkvm_fuzz_text)
    file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/fuzz/fuzzers.txt" CONTENT "${qkvm_fuzz_text}\n")
    # (And each target's one small seed beside them, in fuzz/smallest, which tools/fuzz.ps1 -Canary -Smallest begins
    # from.)
    add_custom_target(fuzz_seeds
        COMMAND "${CMAKE_COMMAND}" -E rm -rf "${CMAKE_BINARY_DIR}/fuzz/seeds" "${CMAKE_BINARY_DIR}/fuzz/smallest"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_BINARY_DIR}/fuzz/seeds" "${CMAKE_BINARY_DIR}/fuzz/smallest"
        COMMAND "${CMAKE_COMMAND}" -E env
            "--modify" "PATH=path_list_prepend:${QKVM_QT_DIR}/bin"
            "--modify" "PATH=path_list_prepend:${QKVM_FFMPEG_DIR}/bin"
            "$<TARGET_FILE:qkvm-fuzz-seeds>" "${CMAKE_BINARY_DIR}/fuzz/seeds" "${CMAKE_BINARY_DIR}/fuzz/smallest"
        DEPENDS qkvm-fuzz-seeds
        COMMENT "Making the fuzz targets' seeds" VERBATIM)
    add_custom_target(fuzz_all DEPENDS ${qkvm_fuzzers} fuzz_seeds)
endif()

# Every program CTest runs fails quietly (base/tests/quiet_failures.cpp, DESIGN.md section 8): a test of which it
# is not said what program it runs, or whose program does not link a quiet library, stops the configuration here,
# so that a new one cannot be forgotten.
function(qkvm_check_quiet_tests directory)
    get_property(tests DIRECTORY "${directory}" PROPERTY TESTS)
    get_property(runs GLOBAL PROPERTY QKVM_TEST_RUNS)
    foreach(test IN LISTS tests)
        set(program "")
        foreach(run IN LISTS runs)
            if(run MATCHES "^${test}=(.+)$")
                set(program "${CMAKE_MATCH_1}")
            endif()
        endforeach()
        if(program STREQUAL "")
            message(FATAL_ERROR "It is not said what program the test ${test} runs: add it with qkvm_add_test, or say "
                "it with qkvm_test_runs beside its add_test.")
        endif()
        if(program STREQUAL "NOTHING")
            continue()
        endif()
        if(NOT TARGET ${program})
            message(FATAL_ERROR "The test ${test} runs ${program}, which is not a program built here.")
        endif()
        get_target_property(links ${program} LINK_LIBRARIES)
        if(NOT "qkvm_test_quiet" IN_LIST links AND NOT "qkvm_test_quiet_static" IN_LIST links)
            message(FATAL_ERROR "The test ${test} runs ${program}, which does not fail quietly: link it with "
                "qkvm_test_quiet (qkvm_test_quiet_static where it carries the C library in it).")
        endif()
    endforeach()
    get_property(subdirectories DIRECTORY "${directory}" PROPERTY SUBDIRECTORIES)
    foreach(subdirectory IN LISTS subdirectories)
        qkvm_check_quiet_tests("${subdirectory}")
    endforeach()
endfunction()
qkvm_check_quiet_tests("${CMAKE_CURRENT_SOURCE_DIR}")

# The tests' files where the tests are to find them (QKVM_TEST_FILES above): in every definition of every target here
# that names a file or folder of the source tree by its full path, the source folder becomes that one.
function(qkvm_move_test_files directory)
    get_property(targets DIRECTORY "${directory}" PROPERTY BUILDSYSTEM_TARGETS)
    foreach(target IN LISTS targets)
        foreach(property IN ITEMS COMPILE_DEFINITIONS INTERFACE_COMPILE_DEFINITIONS)
            get_target_property(definitions ${target} ${property})
            if(definitions)
                string(REPLACE "=\"${CMAKE_SOURCE_DIR}" "=\"${QKVM_TEST_FILES}" moved "${definitions}")
                set_property(TARGET ${target} PROPERTY ${property} "${moved}")
            endif()
        endforeach()
    endforeach()
    get_property(subdirectories DIRECTORY "${directory}" PROPERTY SUBDIRECTORIES)
    foreach(subdirectory IN LISTS subdirectories)
        qkvm_move_test_files("${subdirectory}")
    endforeach()
endfunction()
if(NOT QKVM_TEST_FILES STREQUAL CMAKE_SOURCE_DIR)
    qkvm_move_test_files("${CMAKE_CURRENT_SOURCE_DIR}")
endif()
