# FFmpeg as tools/build_ffmpeg.ps1 built it (or tools/fetch_ffmpeg.ps1 brought it, for development). Only the two
# libraries the engine uses: packets arrive
# already cut, and colours are turned in the shader (DESIGN.md section 9).
add_library(qkvm_ffmpeg INTERFACE)
target_include_directories(qkvm_ffmpeg SYSTEM INTERFACE "${QKVM_FFMPEG_DIR}/include")
target_link_libraries(qkvm_ffmpeg INTERFACE "${QKVM_FFMPEG_DIR}/lib/avcodec.lib" "${QKVM_FFMPEG_DIR}/lib/avutil.lib")

# The shaders are compiled when the engine is built, by the compiler of the Windows SDK, each into a
# header of bytes: the program carries no shader compiler and reads no shader file.
find_program(QKVM_FXC fxc REQUIRED)
set(QKVM_SHADER_HEADERS "")
function(qkvm_shader name kind variable)
    set(source "${CMAKE_CURRENT_SOURCE_DIR}/shaders/${name}.${kind}.hlsl")
    set(header "${CMAKE_CURRENT_BINARY_DIR}/shaders/${name}.${kind}.h")
    add_custom_command(
        OUTPUT "${header}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/shaders"
        COMMAND "${QKVM_FXC}" /nologo /T ${kind}_4_0 /E main /O3 /WX /Fh "${header}" /Vn ${variable} "${source}"
        DEPENDS "${source}" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/tile.hlsli"
        COMMENT "Compiling the shader ${name}.${kind}.hlsl"
        VERBATIM
    )
    set(QKVM_SHADER_HEADERS ${QKVM_SHADER_HEADERS} "${header}" PARENT_SCOPE)
endfunction()
qkvm_shader(quad vs g_quadVs)
qkvm_shader(planar ps g_planarPs)
qkvm_shader(card ps g_cardPs)
qkvm_shader(fill ps g_fillPs)

# The engine knows nothing of Qt (DESIGN.md section 1). Nothing of FFmpeg or Direct3D shows in its headers.
add_library(qkvm_engine STATIC
    include/qkvm/engine/about.h
    include/qkvm/engine/gpu.h
    include/qkvm/engine/scene.h
    include/qkvm/engine/types.h
    src/about.cpp
    src/d3d.h
    src/decode_pool.cpp
    src/decode_pool.h
    src/decoder.cpp
    src/decoder.h
    src/endings.cpp
    src/endings.h
    src/ffmpeg.h
    src/gpu_core.cpp
    src/gpu_core.h
    src/gpu_door.cpp
    src/host_line.cpp
    src/host_line.h
    src/scene_core.cpp
    src/stills_gate.cpp
    src/stills_gate.h
    src/stream_core.cpp
    src/stream_core.h
    src/surface.cpp
    ${QKVM_SHADER_HEADERS}
)
set_target_properties(qkvm_engine PROPERTIES AUTOMOC OFF AUTOUIC OFF AUTORCC OFF)
target_include_directories(qkvm_engine PUBLIC include PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/shaders")
# (qkvm_still_shape: what a still is held to before FFmpeg is handed it, base/still_shape.h.)
target_link_libraries(qkvm_engine PUBLIC qkvm_base PRIVATE qkvm_build qkvm_ffmpeg qkvm_still_shape d3d11 dxgi dxguid)

qkvm_add_test(test_engine_about SOURCES tests/test_about.cpp LIBRARIES qkvm_engine)
# The pool of decoding threads by itself, with work that blocks (it is the engine's own, in src).
qkvm_add_test(test_engine_decode_pool SOURCES tests/test_decode_pool.cpp LIBRARIES qkvm_engine)
target_include_directories(test_engine_decode_pool PRIVATE src)
# A card's still made smaller, by itself, with FFmpeg's headers (it is the engine's own, in src).
qkvm_add_test(test_engine_shrink SOURCES tests/test_shrink.cpp LIBRARIES qkvm_engine qkvm_ffmpeg)
target_include_directories(test_engine_shrink PRIVATE src)
# How many units of H.264 one picture is read as having at the most (base/h264.h), and a picture of more refused by the
# decoders on the processor as every picture the gate refuses (it is the engine's own, in src). A program of its own:
# test_engine_scene, where the gate's other refusals are tried, needs the build box's graphics card.
qkvm_add_test(test_engine_units SOURCES tests/test_units.cpp LIBRARIES qkvm_engine qkvm_ffmpeg)
target_include_directories(test_engine_units PRIVATE src)
# A window's engine ends without waiting for a picture that is still being decoded (9-C1): judged by a decoding the test
# holds, never by the clock.
qkvm_add_test(test_engine_endings SOURCES tests/test_endings.cpp tests/held_decoding.h
    LIBRARIES qkvm_engine qkvm_clips)
target_compile_definitions(test_engine_endings PRIVATE QKVM_TESTDATA="${CMAKE_SOURCE_DIR}/.testdata")
# What a still is held to before FFmpeg is handed it (base/still_shape.h, 9-C1): each crafted still refused, unread, and
# the stills of every producer decoded as before (Qt's own writers, and the made pictures of tools/make_testdata.ps1).
qkvm_add_test(test_engine_stills SOURCES tests/test_stills.cpp tests/crafted_stills.h
    LIBRARIES qkvm_engine qkvm_ffmpeg qkvm_still_shape Qt6::Gui psapi)
target_include_directories(test_engine_stills PRIVATE src)
target_compile_definitions(test_engine_stills PRIVATE QKVM_TESTDATA="${CMAKE_SOURCE_DIR}/.testdata")
# The watcher a test program of the engine that waits on Windows or on the engine's own ending begins (tests/stand_still.h:
# test_engine_realtime does), so that one that stands still is ended inside CTest's limit with its threads' places said.
# Tried by this one, on a child of its own that stands still and one that goes on.
qkvm_add_test(test_engine_stand_still SOURCES tests/test_stand_still.cpp LIBRARIES qkvm_engine)
qkvm_add_test(test_engine_scene SOURCES tests/test_scene.cpp LIBRARIES qkvm_engine qkvm_clips dxgi)
target_compile_definitions(test_engine_scene PRIVATE QKVM_TESTDATA="${CMAKE_SOURCE_DIR}/.testdata")
# Its limit under the address sanitizer is a measured one. Gate int1202m (2026-12-04) ended it at the two minutes of
# every program with 51 of its 85 cases done, on a day the VM that runs the gate was slow all through (tiny programs
# took 20 to 36 s more than their 0.3 s). The program alone on that VM takes 36 to 41 s; beside 24 busy processes 46 s,
# beside 48 106 s, beside 72 184.6 s, and beside 96 (four for each of its 24 processors) 237.6 and 231.2 s. The limit is
# about 57% above the worst of them: 360. Debug and Release keep the two minutes (Debug took 46.4 s in that gate).
# (tools/test_review_guards.ps1 holds each preset to it, from CTest's own list.)
set_tests_properties(test_engine_scene PROPERTIES TIMEOUT "$<IF:$<CONFIG:RelWithDebInfo>,360,120>")
# Whether the engine does in time what test_engine_scene and test_engine_decode_pool show it does: judged by the clock,
# so run alone (RUN_SERIAL), never beside other test programs, where a busy PC's holding of a thread would be taken for
# a slow engine. (The pool is the engine's own, in src. tools/test_review_guards.ps1 holds it to RUN_SERIAL in every
# preset, from CTest's own list.) Its limit, 180 s, is above what its own watch gives it (mostFor, 100 s), the watch's
# report (10 s) and the loader's minute that the watch does not count where the system's clock was stepped back before
# its first initializer (stand_still.h, loaderMostUs): the watch ends a program that stands still first, and says where
# it stood (v5.4).
qkvm_add_test(test_engine_realtime SOURCES tests/test_engine_realtime.cpp LIBRARIES qkvm_engine qkvm_clips TIMEOUT 180)
target_include_directories(test_engine_realtime PRIVATE src)
target_compile_definitions(test_engine_realtime PRIVATE QKVM_TESTDATA="${CMAKE_SOURCE_DIR}/.testdata")
set_tests_properties(test_engine_realtime PROPERTIES RUN_SERIAL TRUE)
