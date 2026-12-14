# Intel AMT's redirection port (docs/amt-design.md section 2, Screen): its handshake, up to where the remote screen's
# RFB begins, read and written. Plain C++ on the standard library alone, as bmc/ is: it knows nothing of Qt, of the
# network, of the password or of time, so that it is tested and fuzzed by itself (core's AmtScreen runs it over a
# connection).
add_library(qkvm_amt STATIC include/qkvm/amt/redirection.h src/redirection.cpp)
set_target_properties(qkvm_amt PROPERTIES AUTOMOC OFF AUTOUIC OFF AUTORCC OFF)
target_include_directories(qkvm_amt PUBLIC include)
# It reads what answers on a port of the network, in the program's own process: every index of the standard library's
# is checked, the release build's too (as bmc/'s readers are).
target_compile_definitions(qkvm_amt PRIVATE _MSVC_STL_HARDENING=1)
target_link_libraries(qkvm_amt PUBLIC qkvm_base PRIVATE qkvm_build)

qkvm_add_test(test_amt_redirection SOURCES tests/test_redirection.cpp tests/engine_says.h LIBRARIES qkvm_amt)
# Handshakes made by chance, cut anywhere and damaged every which way, the same at every run, held to the handshake's
# promises (fuzz/fuzz_redirection.h, the fuzz target's own harness).
qkvm_add_test(test_amt_redirection_fuzz
    SOURCES tests/test_redirection_fuzz.cpp tests/engine_says.h fuzz/fuzz_redirection.h LIBRARIES qkvm_amt)

# libFuzzer's target (the fuzz preset, which the gate runs: CMakeLists.txt, qkvm_add_fuzzer), with the handshake
# compiled into it again; its seeds by the seed maker (core/fuzz/make_seeds.cpp, from tests/engine_says.h). By hand:
#     cmake --preset fuzz; cmake --build --preset fuzz
#     build\fuzz\bin\fuzz_amt_redirection <corpus> build\fuzz\fuzz\seeds\amt_redirection -max_len=4096
if(QKVM_FUZZ)
    qkvm_add_fuzzer(fuzz_amt_redirection SOURCES fuzz/fuzz_redirection.cpp fuzz/fuzz_redirection.h src/redirection.cpp
        INCLUDES include MAX_LEN 4096 MALLOC_MB 16 SEEDS amt_redirection)
else()
    # (Compiled, not linked, in the other presets: the gate's clang-tidy reads it with the flags it is built with.)
    add_library(qkvm_amt_fuzz_way_in OBJECT fuzz/fuzz_redirection.cpp)
    target_link_libraries(qkvm_amt_fuzz_way_in PRIVATE qkvm_build qkvm_base qkvm_amt)
    set_target_properties(qkvm_amt_fuzz_way_in PROPERTIES AUTOMOC OFF AUTOUIC OFF AUTORCC OFF)
endif()
