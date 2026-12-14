# What all parts share. Headers only, but for qkvm_still_shape below.
add_library(qkvm_base INTERFACE)
target_include_directories(qkvm_base INTERFACE include)

# What a JPEG or PNG still from outside is held to before FFmpeg or Qt sees a byte of it (still_shape.h, the second
# security review of 0.3.0, 9-C1): the engine holds its stills to it, the interface a KVM's snapshot a screen watch
# compares and an alert's picture opened. Plain C++ on the standard library and the program's own inflater (qkvm_rfb);
# every index of the standard library's checked in every build, the release one too, as in rfb/ and bmc/.
add_library(qkvm_still_shape STATIC include/qkvm/base/still_shape.h src/still_shape.cpp)
set_target_properties(qkvm_still_shape PROPERTIES AUTOMOC OFF AUTOUIC OFF AUTORCC OFF)
target_compile_definitions(qkvm_still_shape PRIVATE _MSVC_STL_HARDENING=1)
target_link_libraries(qkvm_still_shape PUBLIC qkvm_base PRIVATE qkvm_build qkvm_rfb)

# libFuzzer's target of still_shape (the fuzz preset, which the gate runs: CMakeLists.txt, qkvm_add_fuzzer), the
# second security review of 0.3.0: still_shape.cpp and the inflater it reads a PNG's picture data with compiled into it
# again; its seeds, by the seed maker (core/fuzz), the stills of engine/tests/crafted_stills.h and of every producer. By
# hand, for as long as one likes:
#     cmake --preset fuzz; cmake --build --preset fuzz
#     build\fuzz\bin\fuzz_still_shape <corpus> build\fuzz\fuzz\seeds\still_shape -max_len=16384 -malloc_limit_mb=64
# The inflater is built into it without libFuzzer's eyes (the address sanitizer and the library's hardening kept), as
# fuzz_rfb_inflate fuzzes it: with them it read a still's picture data at some 2 to 4 MB/s, and a still within the
# reader's rules and MAX_LEN, a PNG whose stream of zeros inflates to 16 MB, took 17 s a run, the test data's 16-bit PNG
# still 0.4 to 0.8 s; without them, 1.9 to 3.8 s and 0.1 s (measured 2026-12-13).
if(QKVM_FUZZ)
    add_library(qkvm_still_shape_fuzz_inflater OBJECT ../rfb/src/inflate.cpp)
    target_compile_definitions(qkvm_still_shape_fuzz_inflater
        PRIVATE _MSVC_STL_HARDENING=1 _MSVC_STL_USE_ABORT_AS_DOOM_FUNCTION=1)
    target_include_directories(qkvm_still_shape_fuzz_inflater PRIVATE ../rfb/include)
    target_link_libraries(qkvm_still_shape_fuzz_inflater PRIVATE qkvm_build qkvm_base)
    set_target_properties(qkvm_still_shape_fuzz_inflater PROPERTIES AUTOMOC OFF AUTOUIC OFF AUTORCC OFF)
    qkvm_add_fuzzer(fuzz_still_shape
        SOURCES fuzz/fuzz_still_shape.cpp fuzz/fuzz_still_shape.h src/still_shape.cpp include/qkvm/base/still_shape.h
            $<TARGET_OBJECTS:qkvm_still_shape_fuzz_inflater>
        INCLUDES include ../rfb/include MAX_LEN 16384 MALLOC_MB 64 SEEDS still_shape)
else()
    # (Compiled, not linked, in the other presets: the gate's clang-tidy reads it with the flags it is built with.)
    add_library(qkvm_still_shape_fuzz_way_in OBJECT fuzz/fuzz_still_shape.cpp)
    target_link_libraries(qkvm_still_shape_fuzz_way_in PRIVATE qkvm_build qkvm_base qkvm_still_shape qkvm_rfb)
    set_target_properties(qkvm_still_shape_fuzz_way_in PROPERTIES AUTOMOC OFF AUTOUIC OFF AUTORCC OFF)
endif()

qkvm_add_test(test_base_result SOURCES tests/test_result.cpp LIBRARIES qkvm_base)
# What changed of a screen, as one packet: written by core, read by the engine.
qkvm_add_test(test_base_screen_changes SOURCES tests/test_screen_changes.cpp LIBRARIES qkvm_base)

# What every test program is linked with (qkvm_test_quiet, and qkvm_test_quiet_static for one that carries the C
# library in it: CMakeLists.txt), tried on a child of each kind that fails each way.
add_executable(qkvm-test-quiet-child tests/quiet_child.cpp)
target_link_libraries(qkvm-test-quiet-child PRIVATE qkvm_build qkvm_test_quiet)
add_executable(qkvm-test-quiet-child-static tests/quiet_child.cpp)
target_link_libraries(qkvm-test-quiet-child-static PRIVATE qkvm_build qkvm_test_quiet_static)
set_target_properties(qkvm-test-quiet-child-static PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
set_target_properties(qkvm-test-quiet-child qkvm-test-quiet-child-static PROPERTIES AUTOMOC OFF AUTOUIC OFF AUTORCC OFF)
qkvm_add_test(test_base_quiet_failures SOURCES tests/test_quiet_failures.cpp)
add_dependencies(test_base_quiet_failures qkvm-test-quiet-child qkvm-test-quiet-child-static)

# A program of ours whose return address is overwritten on its stack is ended by Windows where the processor guards
# returns (SPEC.md section 3): a child built as every program of ours is (qkvm_build: ARM64's /guard:signret, a release's
# /CETCOMPAT), and its twin built without that guard, which shows that the overwriting itself works.
add_executable(qkvm-test-forged-return tests/forged_return.cpp)
target_link_libraries(qkvm-test-forged-return PRIVATE qkvm_build qkvm_test_quiet)
# (Nothing of qkvm_build, whose link options would come with it, and with that a release's /CETCOMPAT: its own switches,
# and its quiet failures compiled into it with them.)
add_executable(qkvm-test-forged-return-unguarded tests/forged_return.cpp tests/quiet_failures.cpp)
target_compile_definitions(qkvm-test-forged-return-unguarded PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE)
target_compile_options(qkvm-test-forged-return-unguarded PRIVATE /W4 /WX /permissive- /utf-8 /sdl /guard:cf
    "$<$<STREQUAL:${QKVM_ARCH},arm64>:/guard:signret->")
target_link_options(qkvm-test-forged-return-unguarded PRIVATE /guard:cf "$<$<STREQUAL:${QKVM_ARCH},x64>:/CETCOMPAT:NO>")
set_target_properties(qkvm-test-forged-return qkvm-test-forged-return-unguarded PROPERTIES AUTOMOC OFF AUTOUIC OFF AUTORCC OFF)
qkvm_add_test(test_base_guarded_returns SOURCES tests/test_guarded_returns.cpp)
add_dependencies(test_base_guarded_returns qkvm-test-forged-return qkvm-test-forged-return-unguarded)
