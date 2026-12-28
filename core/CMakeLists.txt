# The program's dealings with a QKVM server, and with the KVMs themselves. Qt Core and Qt Network
# and the approved native WebRTC transport: it knows nothing of windows, of QML or of the engine,
# and its ordinary core tests run without a
# screen (DESIGN.md section 1).
qt_add_library(qkvm_core STATIC
    include/qkvm/core/server_details.h src/server_details.cpp
    include/qkvm/core/read_ahead.h src/read_ahead.cpp
    include/qkvm/core/carried_image.h src/carried_image.cpp
    include/qkvm/core/server_console.h
    include/qkvm/core/server_screen.h src/server_screen.cpp src/screen_reader.h src/screen_reader.cpp
    include/qkvm/core/rfb_screen.h src/rfb_screen.cpp src/rfb_reader.h src/rfb_reader.cpp src/jpeg_pixels.h
    src/jpeg_pixels.cpp
    include/qkvm/core/server_live.h src/server_live.cpp
    include/qkvm/core/typed_keys.h src/typed_keys.cpp
    include/qkvm/core/incidents.h src/incidents.cpp
    include/qkvm/core/quiet_hours.h src/quiet_hours.cpp
    include/qkvm/core/firmware_holes.h src/firmware_holes.cpp
    include/qkvm/core/update_release.h src/update_release.cpp
    include/qkvm/core/updates.h src/updates.cpp
    include/qkvm/core/folder_rights.h src/folder_rights.cpp
    include/qkvm/core/update_cache.h src/update_cache.cpp
    include/qkvm/core/data_folder.h src/data_folder.cpp
    include/qkvm/core/profile.h src/profile.cpp
    include/qkvm/core/amt_answers.h src/amt_answers.cpp
    include/qkvm/core/amt_asker.h src/amt_asker.cpp
    include/qkvm/core/amt_device.h src/amt_device.cpp src/amt_setup.cpp src/amt_inside.h
    include/qkvm/core/amt_identity.h src/amt_identity.cpp
    include/qkvm/core/amt_screen.h src/amt_screen.cpp
    include/qkvm/core/auto_start.h
    include/qkvm/core/awake_line.h
    include/qkvm/core/connection.h
    include/qkvm/core/device_line.h
    include/qkvm/core/discovery.h
    include/qkvm/core/h264_rtp.h
    include/qkvm/core/picture_box.h
    include/qkvm/core/webrtc_receiver.h
    include/qkvm/core/webrtc_offer.h
    include/qkvm/core/kvmd_webrtc.h
    include/qkvm/core/exchange.h
    include/qkvm/core/exchange_work.h
    include/qkvm/core/board_holds.h
    include/qkvm/core/kept_with.h
    include/qkvm/core/kvm_adding.h
    include/qkvm/core/kvm_certificate.h
    include/qkvm/core/kvm_editing.h
    include/qkvm/core/kvm_probe.h
    include/qkvm/core/kvm_times.h
    include/qkvm/core/kvmd_answers.h
    include/qkvm/core/kvmd_console_line.h
    include/qkvm/core/jetkvm_connection.h
    include/qkvm/core/jetkvm_device.h
    include/qkvm/core/jetkvm_kept.h
    include/qkvm/core/jetkvm_media.h
    include/qkvm/core/jetkvm_live.h
    include/qkvm/core/jetkvm_viewer.h
    include/qkvm/core/redfish_answers.h
    include/qkvm/core/redfish_device.h
    include/qkvm/core/proxmox_adding.h
    include/qkvm/core/proxmox_answers.h
    include/qkvm/core/proxmox_device.h
    include/qkvm/core/kvmd_device.h
    include/qkvm/core/kvmd_input.h
    include/qkvm/core/device_asker.h
    include/qkvm/core/kvmd_live.h
    include/qkvm/core/kvmd_media.h
    include/qkvm/core/handoff.h
    include/qkvm/core/own_device.h
    include/qkvm/core/own_media.h
    include/qkvm/core/own_sign_in.h
    include/qkvm/core/calls_out.h src/calls_out.cpp
    include/qkvm/core/sign_in_pacing.h
    include/qkvm/core/kvmd_codes.h src/kvmd_codes.cpp src/kvmd_two_factor.cpp
    include/qkvm/core/pacing_file.h
    include/qkvm/core/kvmd_stream.h
    include/qkvm/core/left_down.h src/left_down.cpp
    include/qkvm/core/power_light.h
    include/qkvm/core/live.h
    include/qkvm/core/live_link.h
    include/qkvm/core/local_wall.h
    include/qkvm/core/media_place.h
    include/qkvm/core/multipart_pictures.h
    include/qkvm/core/network_end.h
    include/qkvm/core/networks.h
    include/qkvm/core/open_in.h
    include/qkvm/core/own_actions.h
    include/qkvm/core/screen_watch.h
    include/qkvm/core/scrypt.h
    include/qkvm/core/sealing.h
    include/qkvm/core/secrets.h
    include/qkvm/core/server_client.h
    include/qkvm/core/server_types.h
    include/qkvm/core/settings.h
    include/qkvm/core/setup_overrides.h
    include/qkvm/core/several_inputs_seen.h
    include/qkvm/core/strict_json.h
    include/qkvm/core/tailnet.h
    include/qkvm/core/tls.h
    include/qkvm/core/certificate_fetches.h
    include/qkvm/core/certificate_revocation.h
    include/qkvm/core/vnc_auth.h
    include/qkvm/core/vnc_device.h
    include/qkvm/core/wall_exchange.h
    include/qkvm/core/wall_feed.h
    include/qkvm/core/wall_source.h
    include/qkvm/core/wiped.h
    src/awake_line.cpp
    src/cng.h
    src/connection.cpp
    src/device_line.cpp
    src/line_threads.h src/line_threads.cpp
    src/discovery.cpp
    src/tailnet.cpp
    src/handoff.cpp
    src/h264_rtp.cpp
    src/picture_box.cpp
    src/rtc_sdp.h src/rtc_sdp.cpp
    src/rtc_seam.h
    src/webrtc_receiver.cpp
    src/webrtc_offer.cpp
    src/kvmd_webrtc.cpp
    include/qkvm/core/video_diagnostics.h
    src/video_diagnostics.cpp
    src/watched_lock.h
    src/exchange.cpp
    src/exchange_work.cpp
    src/kvm_adding.cpp
    src/kvm_certificate.cpp
    src/kvm_editing.cpp
    src/kvm_probe.cpp
    src/kvmd_answers.cpp
    src/kvmd_console_line.cpp
    src/device_asker.cpp
    src/own_line_reply.h src/own_line_reply.cpp
    src/timed_body.h
    src/sign_in_pacing.cpp
    src/pacing_file.cpp
    src/jetkvm_connection.cpp
    src/jetkvm_keys.cpp
    src/jetkvm_words.h src/jetkvm_words.cpp
    src/jetkvm_typing.cpp
    src/jetkvm_device.cpp
    src/jetkvm_media.cpp
    src/jetkvm_media_answers.cpp
    src/jetkvm_upload.cpp
    src/jetkvm_live.cpp
    src/jetkvm_viewer.cpp
    src/redfish_answers.cpp
    src/redfish_device.cpp
    src/redfish_console_way.cpp
    src/redfish_screen.cpp
    src/redfish_setup.cpp
    src/proxmox_adding.cpp
    src/proxmox_answers.cpp
    src/proxmox_device.cpp
    src/proxmox_media.cpp
    src/proxmox_screen.cpp
    src/board_holds.cpp
    src/kvmd_board.cpp
    src/kvmd_reset.cpp
    src/kvmd_fingerbot.cpp
    src/kvmd_media.cpp
    src/kvmd_media_answers.cpp
    src/local_wall_media.cpp
    src/kvmd_device.cpp
    src/kvmd_input.cpp
    src/kvmd_live.cpp
    src/kvmd_stream.cpp
    src/live_link.cpp
    src/local_wall.cpp
    src/own_sign_in.cpp
    src/multipart_pictures.cpp
    src/network_end.cpp
    src/networks.cpp
    src/open_in.cpp
    src/own_actions.cpp
    src/screen_watch.cpp
    src/scrypt.cpp
    src/server_client.cpp
    src/server_lines.h src/server_lines.cpp
    src/server_types.cpp
    src/settings.cpp
    src/setup_overrides.cpp
    src/several_inputs_seen.cpp
    src/strict_json.cpp
    src/tls.cpp
    src/certificate_fetches.cpp
    src/certificate_revocation.cpp
    src/revocation_list.h src/revocation_list.cpp
    src/vnc_auth.cpp
    src/vnc_device.cpp
    src/wall_exchange.cpp
    src/wall_feed.cpp
    src/wiped.cpp
    src/windows_auto_start.cpp
    src/windows_certificate.h
    src/windows_sealing.cpp
    src/windows_secrets.cpp
)
target_include_directories(qkvm_core PUBLIC include)
# The keyboard layouts a JetKVM's computer may use (jetkvm_layouts.h): the web's module, kept in data/ as a copy
# (data/jetkvm_layouts-from.txt), made into C++ tables at build time by a tool of its own, Unicode's notice with them.
add_executable(qkvm-make-jetkvm-layouts tools/make_jetkvm_layouts.cpp)
set_target_properties(qkvm-make-jetkvm-layouts PROPERTIES AUTOMOC OFF AUTOUIC OFF AUTORCC OFF)
target_link_libraries(qkvm-make-jetkvm-layouts PRIVATE qkvm_build)
set(qkvm_layouts_made "${CMAKE_CURRENT_BINARY_DIR}/made/jetkvm_layouts.inc")
# (A cross-build cannot run the tool it makes: it runs an x64 build's, QKVM_HOST_TOOLS in the top CMakeLists.txt.)
set(qkvm_layouts_maker qkvm-make-jetkvm-layouts)
set(qkvm_layouts_checked "")
set(qkvm_layouts_maker_source "")
if(CMAKE_CROSSCOMPILING)
    set(qkvm_layouts_maker "${QKVM_HOST_TOOLS}/qkvm-make-jetkvm-layouts.exe")
    if(NOT EXISTS "${qkvm_layouts_maker}")
        message(FATAL_ERROR "A cross-build runs the x64 build's qkvm-make-jetkvm-layouts, and ${qkvm_layouts_maker} is "
            "not there: build it first (cmake --build --preset debug --target qkvm-make-jetkvm-layouts), or say where it "
            "is with QKVM_HOST_TOOLS.")
    endif()
    # (And made again where the tool's source changed, by a tool no older than it: an x64 build's of an earlier tree
    # would make that tree's tables, and nothing would say so. tools/host_tool_check.cmake refuses it.)
    set(qkvm_layouts_maker_source "${CMAKE_CURRENT_SOURCE_DIR}/tools/make_jetkvm_layouts.cpp")
    set(qkvm_layouts_checked COMMAND "${CMAKE_COMMAND}" "-Dtool=${qkvm_layouts_maker}"
        "-Dsource=${qkvm_layouts_maker_source}" -P "${CMAKE_CURRENT_SOURCE_DIR}/tools/host_tool_check.cmake")
endif()
add_custom_command(OUTPUT "${qkvm_layouts_made}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/made"
    ${qkvm_layouts_checked}
    COMMAND ${qkvm_layouts_maker} "${CMAKE_CURRENT_SOURCE_DIR}/data/jetkvm_layouts.py" "${qkvm_layouts_made}"
    DEPENDS ${qkvm_layouts_maker} ${qkvm_layouts_maker_source} "${CMAKE_CURRENT_SOURCE_DIR}/data/jetkvm_layouts.py"
    COMMENT "Making the JetKVM keyboard layouts' tables" VERBATIM)
target_sources(qkvm_core PRIVATE src/jetkvm_layouts.cpp "${qkvm_layouts_made}")
target_include_directories(qkvm_core PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/made")
# The firmware with publicly known holes (firmware_holes.h): the web's own file, byte for byte, in the program itself
# (data/firmware_holes-from.txt).
qt_add_resources(qkvm_core qkvm_firmware_holes
    PREFIX "/qkvm" BASE data
    FILES data/firmware_holes.json
)
set(QKVM_UPDATE_FEED "" CACHE STRING "Stable desktop release manifest HTTPS URL")
set(QKVM_UPDATE_PUBLIC_KEY "" CACHE STRING "Pinned ECDSA P-256 public X and Y, as 128 hexadecimal digits")
if(NOT QKVM_UPDATE_FEED STREQUAL "" OR NOT QKVM_UPDATE_PUBLIC_KEY STREQUAL "")
    string(LENGTH "${QKVM_UPDATE_PUBLIC_KEY}" update_key_length)
    if(NOT QKVM_UPDATE_FEED MATCHES "^https://[A-Za-z0-9./_~:%+-]+$" OR
       NOT QKVM_UPDATE_PUBLIC_KEY MATCHES "^[0-9a-fA-F]+$" OR NOT update_key_length EQUAL 128)
        message(FATAL_ERROR "Updates require an HTTPS feed and a 64-byte P-256 public key. Configure both, or neither.")
    endif()
endif()
configure_file(update_channel.h.in update_channel.h @ONLY)
target_include_directories(qkvm_core PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
# (bcrypt and crypt32: Windows' own cryptography and its reader of certificates, for the wall as a
# file. No library is added for either.)
# (qkvm_bmc and qkvm_rfb: a server's own screen, read in the program's own process, AMI's console and OpenBMC's; and
# FFmpeg's JPEG decoder, the engine's own, for the JPEGs of OpenBMC's console. qkvm_amt: Intel AMT's redirection
# handshake, before the remote screen's RFB.)
target_link_libraries(qkvm_core PUBLIC Qt6::Core Qt6::Network qkvm_base qkvm_bmc qkvm_amt qkvm_rfb
    PRIVATE qkvm_build qkvm_webrtc qkvm_ffmpeg ws2_32 iphlpapi bcrypt crypt32 windowsapp)
# What a server's console says beside its frames is read in server_screen.cpp: that file is built with the standard
# library's own checks in every build, as bmc/ is (bmc/CMakeLists.txt), and refuses a build without them. (The file
# alone: what the checks would cost the rest of qkvm_core is not measured.)
set_source_files_properties(src/server_screen.cpp PROPERTIES COMPILE_DEFINITIONS _MSVC_STL_HARDENING=1)
# ...and so is where its frames are read and what they came to is held, off the interface thread (review 3's HIGH 1).
set_source_files_properties(src/screen_reader.cpp PROPERTIES COMPILE_DEFINITIONS _MSVC_STL_HARDENING=1)
# ...and the same for OpenBMC's console: where its RFB is read, and its JPEGs made into pixels.
set_source_files_properties(src/rfb_reader.cpp src/rfb_screen.cpp src/jpeg_pixels.cpp
    PROPERTIES COMPILE_DEFINITIONS _MSVC_STL_HARDENING=1)

# A server for tests, and secrets kept in memory: here and wherever else the program's dealings with
# a server are tested. And a wall of this PC's own that fails its test rather than have anything
# asked at an address that is not this PC's own: for the tests of the wall as a file, here and of
# its boxes on the screen.
add_library(qkvm_core_stand_in INTERFACE)
target_sources(qkvm_core_stand_in INTERFACE
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/alone_on_ports.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/alone_on_ports.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/kvm_by_hand.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/live_stand_in.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/made_up_kvm.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/media_by_hand.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/memory_secrets.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/redfish_by_hand.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/rights_by_hand.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/stand_in.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/stillness.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/wall_of_a_test.h"
    # (Compiled into each program: an object used from another thread than its own ends it there, with where.)
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/timers_on_their_thread.cpp"
)
target_include_directories(qkvm_core_stand_in INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/tests")
target_link_libraries(qkvm_core_stand_in INTERFACE Qt6::Network Qt6::WebSockets)

qkvm_add_test(test_core_connection SOURCES tests/test_connection.cpp LIBRARIES qkvm_core)
# Measured: 61 s alone in Debug on the fast cores, 55 s of it one case that fills the pacing to its production
# capacity (8192 marks, each made by Windows' SHA-256 over a buffer written over: F5), and 192 s whole on the slow
# cores with a build beside it. 300, about 56% above that.
qkvm_add_test(test_core_sign_in_pacing SOURCES tests/test_sign_in_pacing.cpp LIBRARIES qkvm_core TIMEOUT 300)
# The sessions of the KVMs that ask for a two-factor code, and the codes they did not take, by a clock of the test's.
qkvm_add_test(test_core_kvmd_codes SOURCES tests/test_kvmd_codes.cpp LIBRARIES qkvm_core)
qkvm_add_test(test_core_pacing_file SOURCES tests/test_pacing_file.cpp tests/memory_secrets.h tests/deny_this_user.h
    LIBRARIES qkvm_core)
# The profile's way back at a start of another version (SPEC.md section 11.2), in a scratch folder.
qkvm_add_test(test_core_profile SOURCES tests/test_profile.cpp LIBRARIES qkvm_core)
# A device's password and what is made of it for a sign-in, written over at every boundary where it changes hands (the
# outside review, F5): under the debug heap's hook, which a release build has not (those cases are skipped there).
# (And a console line's API token, a Proxmox guest's, against a console by hand: rfb_console_by_hand.h.)
qkvm_add_test(test_core_secrets_wiped SOURCES tests/test_secrets_wiped.cpp tests/rfb_console_by_hand.h
    tests/proxmox_by_hand.h tests/proxmox_console_by_hand.h LIBRARIES qkvm_core qkvm_core_stand_in Qt6::Gui)
target_compile_definitions(test_core_secrets_wiped PRIVATE QKVM_TESTDATA="${CMAKE_SOURCE_DIR}/.testdata")
target_include_directories(test_core_secrets_wiped PRIVATE "${CMAKE_SOURCE_DIR}/rfb/tests")
# (A qKVM server's client too, its answers made for its roads: more sections than an object file holds by default.)
target_compile_options(test_core_secrets_wiped PRIVATE /bigobj)
qkvm_add_test(test_core_server_details SOURCES tests/test_server_details.cpp LIBRARIES qkvm_core qkvm_core_stand_in)
# Which networks a search may look through: of made-up interfaces, and one look at the PC's own, which sends nothing.
qkvm_add_test(test_core_networks SOURCES tests/test_networks.cpp LIBRARIES qkvm_core)
qkvm_add_test(test_core_discovery SOURCES tests/test_discovery.cpp LIBRARIES qkvm_core qkvm_core_stand_in)
# The machines of a tailnet, asked of a made-up command: this test program itself, never the real one.
qkvm_add_test(test_core_tailnet SOURCES tests/test_tailnet.cpp tests/rights_by_hand.h LIBRARIES qkvm_core advapi32)
# The wall as a file, read and written by the program itself: against files a QKVM server's own
# writer made, which are in the sources (tests/data/export).
qkvm_add_test(test_core_exchange
    SOURCES tests/test_exchange.cpp tests/exchange_by_hand.h tests/windows_gcm_by_hand.h LIBRARIES qkvm_core)
target_compile_definitions(test_core_exchange
    PRIVATE QKVM_EXPORT_EXAMPLES="${CMAKE_CURRENT_SOURCE_DIR}/tests/data/export")
qkvm_add_test(test_core_exchange_written
    SOURCES tests/test_exchange_written.cpp tests/exchange_by_hand.h LIBRARIES qkvm_core)
target_compile_definitions(test_core_exchange_written
    PRIVATE QKVM_EXPORT_EXAMPLES="${CMAKE_CURRENT_SOURCE_DIR}/tests/data/export")
# (43 s Debug, 71 s ASAN on 2026-10-26, about a fifth more since its probe has the program's own limits:
# 240.)
qkvm_add_test(test_core_kvm_adding
    SOURCES tests/test_kvm_adding.cpp tests/held_in_the_clear.h tests/held_in_the_clear.cpp
    LIBRARIES qkvm_core qkvm_core_stand_in ws2_32 TIMEOUT 300)
target_compile_definitions(test_core_kvm_adding PRIVATE QKVM_TESTDATA="${CMAKE_SOURCE_DIR}/.testdata")
# Some ninety changes of a KVM, each against made-up KVMs that are asked and signed in to: two
# minutes where the PC is quick, and more under the address sanitizer. Measured there: 231.7 to 244.6 s in
# gates 22 to 26, and 274.84 s of 300 in gate 27 (92%: every sign-in now asks a first question on a new line,
# and the PC was busy with six builders): 450, about 64% above the worst.
qkvm_add_test(test_core_kvm_editing SOURCES tests/test_kvm_editing.cpp LIBRARIES qkvm_core qkvm_core_stand_in
    TIMEOUT 600)
target_compile_definitions(test_core_kvm_editing PRIVATE QKVM_TESTDATA="${CMAKE_SOURCE_DIR}/.testdata")
qkvm_add_test(test_core_kvm_probe
    SOURCES tests/test_kvm_probe.cpp tests/signer_far_away.h tests/signer_far_away.cpp
    LIBRARIES qkvm_core qkvm_core_stand_in)
target_compile_definitions(test_core_kvm_probe PRIVATE QKVM_TESTDATA="${CMAKE_SOURCE_DIR}/.testdata")
qkvm_add_test(test_core_kvmd_answers SOURCES tests/test_kvmd_answers.cpp LIBRARIES qkvm_core)
# A kvmd KVM's line for keys and mouse. Its limit is measured, as the gate's time margins ask (K1, gate int030m: a
# line's silence and goodbye times in its cases made longer than a stall of a loaded PC, some 25 s more in all; its time
# is waited, not worked): 77 to 87 s in the gate before, now 104 s in debug and 110 s under the sanitizer alone on vm16,
# and in ten runs of each with the rest of the suite beside it, 101 to 107 s in debug and 108 to 113 s under the
# sanitizer. With the silence of a KVM that answers nothing made 4 s (0.3.0's release, over TLS in debug), 128 s in
# debug and 134 s under the sanitizer, each beside the other's build and run on a test machine. 240, nearly twice
# the worst.
qkvm_add_test(test_core_kvmd_console_line
    SOURCES tests/test_kvmd_console_line.cpp LIBRARIES qkvm_core qkvm_core_stand_in TIMEOUT 240)
target_compile_definitions(test_core_kvmd_console_line PRIVATE QKVM_TESTDATA="${CMAKE_SOURCE_DIR}/.testdata")
# Measured with all of 0.2.1's cases in it (2026-11-29, 206 of them; its time is waited, not worked; the outside review
# of 0.2.1: the sum of its parts was never measured): on the build box 143 s in Debug beside other jobs and 145 s under
# the address sanitizer, 146 s in Debug on a test VM. 300, about twice that.
qkvm_add_test(test_core_device_asker
    SOURCES tests/test_device_asker.cpp tests/signer_far_away.h tests/signer_far_away.cpp tests/held_at.h
    tests/line_ends.h tests/line_ends.cpp tests/held_in_the_clear.h tests/held_in_the_clear.cpp tests/slow_way.h
    LIBRARIES qkvm_core qkvm_core_stand_in ws2_32 TIMEOUT 300)
target_compile_definitions(test_core_device_asker PRIVATE QKVM_TESTDATA="${CMAKE_SOURCE_DIR}/.testdata")
target_include_directories(test_core_device_asker PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src") # (own_line_reply.h)
# What a manager that endOffThisThread ended leaves behind on the thread it was made on, looked at past the longest Qt
# keeps an idle line, which the case measures (120 s is possible): 300.
qkvm_add_test(test_core_network_end SOURCES tests/test_network_end.cpp LIBRARIES qkvm_core qkvm_core_stand_in
    TIMEOUT 300)
target_compile_definitions(test_core_network_end PRIVATE QKVM_TESTDATA="${CMAKE_SOURCE_DIR}/.testdata")
qkvm_add_test(test_core_redfish_answers SOURCES tests/test_redfish_answers.cpp LIBRARIES qkvm_core)
# A server's controller against stand-ins on this PC's loopback address, some of which wait out a sign-out
# that dawdles or a pause after a refused password: a program for each part of its driver (its sign-in and
# sessions; which server answers; how it is; its buttons; the way into its console), each well inside the
# limit of one (one program was at three quarters of it in gate 23, and grew with every step).
foreach(part IN ITEMS sign_in which_server look buttons console setup setup_queued rfb)
    qkvm_add_test(test_core_redfish_${part}
        SOURCES tests/test_redfish_${part}.cpp tests/redfish_device_tests.h LIBRARIES qkvm_core qkvm_core_stand_in)
    target_include_directories(test_core_redfish_${part} PRIVATE "${CMAKE_SOURCE_DIR}/rfb/tests")
    target_compile_definitions(test_core_redfish_${part} PRIVATE QKVM_TESTDATA="${CMAKE_SOURCE_DIR}/.testdata")
endforeach()
# Measured: its sign-in and sessions took 86.3 to 93.8 s in gate 33's three runs (the sanitizer's the slowest), and
# 110 s alone in Debug once three drivers at a slow board's pace came in (42175c1): about 135 s to be expected for the
# sanitizer's on a busy PC. 220, about 63% above that.
set_tests_properties(test_core_redfish_sign_in PROPERTIES TIMEOUT 220)
# Its start into BIOS setup took 157 s (release), 161 s (debug) and 163 s (the sanitizer's) on the build box once the
# rows of D1's followed task came in, and with the rows of round 3 of the fuzz work's review 177 to 185 s in gate box11;
# but 236 to 475 s on the loaded build box (five builders' jobs beside a gate's), past the 400 it had, with the outside
# review of 0.2.0's area 5 and a restart given room in the tests whose subject is not its time. Two programs since: the
# press itself, what is kept beside the settings and the way out (setup); and a change the controller only queued, its
# task followed, and the prune of records (setup_queued). Measured on the loaded build box: see the commit. 400 each.
# The setup program grew to 94 cases with the seventh re-check of the outside review of 0.2.1 (75 at gate int1202n):
# 373 to 389 s of its 400 in gate int1202q's three builds on the gate VM. 700 for it, some 80% above the worst.
set_tests_properties(test_core_redfish_setup PROPERTIES TIMEOUT 700)
set_tests_properties(test_core_redfish_setup_queued PROPERTIES TIMEOUT 400)
# A virtual machine on Proxmox VE (c9b, wave 2): what its API says, read without a network; and its driver against a
# stand-in on this PC's loopback address (its token, its card, the guests a token may see).
qkvm_add_test(test_core_proxmox_answers SOURCES tests/test_proxmox_answers.cpp LIBRARIES qkvm_core)
qkvm_add_test(test_core_proxmox_device
    SOURCES tests/test_proxmox_device.cpp tests/proxmox_device_tests.h tests/proxmox_by_hand.h
    LIBRARIES qkvm_core qkvm_core_stand_in)
target_compile_definitions(test_core_proxmox_device PRIVATE QKVM_TESTDATA="${CMAKE_SOURCE_DIR}/.testdata")
# Rule 30: a guest is the one it was added for, by its SMBIOS UUID.
qkvm_add_test(test_core_proxmox_same_guest
    SOURCES tests/test_proxmox_same_guest.cpp tests/proxmox_device_tests.h tests/proxmox_by_hand.h
    LIBRARIES qkvm_core qkvm_core_stand_in)
target_compile_definitions(test_core_proxmox_same_guest PRIVATE QKVM_TESTDATA="${CMAKE_SOURCE_DIR}/.testdata")
# Its power buttons: start, shut down, stop, reset, and the wait for a start or a stop with Proxmox's task.
# Measured: 113.0 s Release, 115.0 s Debug and 116.9 s ASAN of 120 in gate box22 (2026-11-22), once the rows of the
# outside review 2's 4.1, 4.2 and 4.4 came in, each of which waits out a slow reading, a bound or a late answer by
# the clock: about the same in every preset, so the time is waited, not worked. 240, about twice the worst.
qkvm_add_test(test_core_proxmox_power
    SOURCES tests/test_proxmox_power.cpp tests/proxmox_device_tests.h tests/proxmox_by_hand.h
    LIBRARIES qkvm_core qkvm_core_stand_in TIMEOUT 240)
target_compile_definitions(test_core_proxmox_power PRIVATE QKVM_TESTDATA="${CMAKE_SOURCE_DIR}/.testdata")
# Its console: vncproxy's ticket, vncwebsocket on this program's own line, RFB with the ticket's one-time password.
qkvm_add_test(test_core_proxmox_console
    SOURCES tests/test_proxmox_console.cpp tests/proxmox_device_tests.h tests/proxmox_by_hand.h
    tests/proxmox_console_by_hand.h tests/rfb_console_by_hand.h tests/live_on_the_wall.h tests/memory_secrets.h
    LIBRARIES qkvm_core qkvm_core_stand_in)
target_include_directories(test_core_proxmox_console PRIVATE "${CMAKE_SOURCE_DIR}/rfb/tests")
# On this PC's own wall: a guest added from what a token lists, its card, its stored shape (and that the published
# 0.1.2 keeps it as it stands), its buttons through the wall, the number it gives kept with it.
qkvm_add_test(test_core_local_wall_proxmox
    SOURCES tests/test_local_wall_proxmox.cpp tests/proxmox_device_tests.h tests/proxmox_by_hand.h
    tests/memory_secrets.h tests/vnc_by_hand.h
    LIBRARIES qkvm_core qkvm_core_stand_in)
target_compile_definitions(test_core_local_wall_proxmox PRIVATE QKVM_TESTDATA="${CMAKE_SOURCE_DIR}/.testdata")
# (A VNC server by hand beside the guests: a wall of both families, after the rebase onto the VNC servers.)
target_include_directories(test_core_local_wall_proxmox PRIVATE "${CMAKE_SOURCE_DIR}/rfb/tests")
target_compile_definitions(test_core_proxmox_console PRIVATE QKVM_TESTDATA="${CMAKE_SOURCE_DIR}/.testdata")
# Its virtual media (step 7): an ISO image on Proxmox's storages in the guest's CD-ROM drive and taken out, rule 30
# right before each change, and through this PC's own wall.
qkvm_add_test(test_core_proxmox_media
    SOURCES tests/test_proxmox_media.cpp tests/proxmox_device_tests.h tests/proxmox_by_hand.h tests/memory_secrets.h
    LIBRARIES qkvm_core qkvm_core_stand_in)
target_compile_definitions(test_core_proxmox_media PRIVATE QKVM_TESTDATA="${CMAKE_SOURCE_DIR}/.testdata")
# Measured: 64.5 to 66.6 s in gate 31's three runs; 87 s alone in Debug once the hold's rows came in (d8963b4), and the
# PC busy with builders adds about an eighth. 160, about 57% above the worst to be expected (about 100 s).
qkvm_add_test(test_core_jetkvm_device SOURCES tests/test_jetkvm_device.cpp LIBRARIES qkvm_core qkvm_core_stand_in
    TIMEOUT 240)
target_compile_definitions(test_core_jetkvm_device PRIVATE QKVM_TESTDATA="${CMAKE_SOURCE_DIR}/.testdata")
# Measured anew once the cases of a KVM of several inputs came in (the outside review of 0.2.1): on the build box
# 210.2 s and 210.5 s (behind other jobs) under the address sanitizer, 197 s with real
# windows, 165 to 216 s in Debug (the last two behind other jobs); 168 to 214 s in Debug on the test VMs.
# About the same in every preset: the time is waited, not worked. 400, about 90% above the worst on the box, so that a
# busy box stays well inside the gate's 85%.
qkvm_add_test(test_core_kvmd_device SOURCES tests/test_kvmd_device.cpp LIBRARIES qkvm_core qkvm_core_stand_in
    TIMEOUT 500)
target_compile_definitions(test_core_kvmd_device PRIVATE QKVM_TESTDATA="${CMAKE_SOURCE_DIR}/.testdata")
# Signing in to a KVM that asks for a two-factor code, rule by rule against a made-up one that asks for it as kvmd does.
# (With a maker's certificates and its list made as it runs: the one that was withdrawn, 0.6.0.)
qkvm_add_test(test_core_kvmd_two_factor
    SOURCES tests/test_kvmd_two_factor.cpp tests/certificates_by_hand.h tests/revocation_by_hand.h
    LIBRARIES qkvm_core qkvm_core_stand_in bcrypt TIMEOUT 240)
target_compile_definitions(test_core_kvmd_two_factor PRIVATE QKVM_TESTDATA="${CMAKE_SOURCE_DIR}/.testdata")
# And such a KVM on this PC's own wall: added, changed, taken off, and asked for its code on its card.
qkvm_add_test(test_core_local_wall_codes
    SOURCES tests/test_local_wall_codes.cpp tests/certificates_by_hand.h tests/revocation_by_hand.h
    LIBRARIES qkvm_core qkvm_core_stand_in bcrypt)
# The boxes that add a KVM, change one and list a Proxmox's guests, given up at the worst moments, each family against
# its stand-in: nothing of a password goes any more, and no driver is freed while it is on the stack (CallsOut).
qkvm_add_test(test_core_box_given_up
    SOURCES tests/test_box_given_up.cpp tests/amt_by_hand.h tests/jetkvm_by_hand.h tests/made_up_kvm.h
    tests/memory_secrets.h tests/proxmox_by_hand.h tests/proxmox_device_tests.h tests/redfish_by_hand.h
    tests/vnc_by_hand.h
    LIBRARIES qkvm_core qkvm_core_stand_in TIMEOUT 300)
target_include_directories(test_core_box_given_up PRIVATE "${CMAKE_SOURCE_DIR}/rfb/tests")
target_compile_definitions(test_core_box_given_up PRIVATE QKVM_TESTDATA="${CMAKE_SOURCE_DIR}/.testdata")
# (More tests than the sections an object file holds by default in Debug, C1128.)
target_compile_options(test_core_box_given_up PRIVATE /bigobj)
# How soon keys follow the read of a KVM's switch, and on which connection (the outside review of 0.2.1): apart from
# test_core_kvmd_device, which stood near its limit then. Winsock's own for a server in the clear that lets callers in late
# (held_in_the_clear.h). Its limit is measured, as the gate's time margins ask (F2: 102.2 s of the two minutes, 85%,
# under the address sanitizer in gate int030l): 79.9 s in release, 85.9 in debug and 102.2 under the sanitizer there,
# and 94 to 100 s under the sanitizer in six runs on the builder VMs, at 55 to 61 cases: most of it waited, not worked.
# 200, about twice the worst.
qkvm_add_test(test_core_kvmd_keys
    SOURCES tests/test_kvmd_keys.cpp tests/held_in_the_clear.h tests/held_in_the_clear.cpp
    LIBRARIES qkvm_core qkvm_core_stand_in ws2_32 TIMEOUT 200)
target_compile_definitions(test_core_kvmd_keys PRIVATE QKVM_TESTDATA="${CMAKE_SOURCE_DIR}/.testdata")
target_include_directories(test_core_kvmd_keys PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src") # (line_threads.h)
# What the wall keeps across its starts of the KVMs that showed several inputs (settings.json.several-inputs; the outside
# review of 0.2.1), and what that holds a KVM of the wall to at a start.
qkvm_add_test(test_core_several_inputs SOURCES tests/test_several_inputs_seen.cpp
    LIBRARIES qkvm_core qkvm_core_stand_in)
# A kvmd KVM's power board, apart from the rest of its driver (whose program was at 59% of its limit, 148 s alone in
# Debug on the slow cores, on 2026-11-05). Its limit is measured once the reset judged by the screen came in (0.4.0, 23
# cases and rows of some 53 s together; the program was 80 to 86 s before): 111.8 to 118.9 s of the two minutes in a
# full run of every program (release, Debug, and under the address sanitizer), 116 s alone in Debug and 130 s under the
# address sanitizer on a busy test machine. The time is waited, not worked: the watches run on real time, made short
# already, and shorter still would put the races they look at within a few hundred milliseconds of each other. 240,
# about 85% above the worst seen, so that a busy machine stays well inside the time margins.
qkvm_add_test(test_core_kvmd_board SOURCES tests/test_kvmd_board.cpp tests/holds_clock.h
    LIBRARIES qkvm_core qkvm_core_stand_in TIMEOUT 240)
target_compile_definitions(test_core_kvmd_board PRIVATE QKVM_TESTDATA="${CMAKE_SOURCE_DIR}/.testdata")
# This PC's own screen watches (c7): pictures compared off the interface thread, alerts and their pictures kept. Its
# limit is measured, as the gate's time margins ask (F2: 100.4 s of the two minutes, 84%, under the address sanitizer
# in gate int030l, among the last programs of its run): 33.7 s in release and 53.5 in debug there, and 68 to 122 s
# under the sanitizer on the builder VMs, at 66 to 71 cases (122 while another VM of the same host fuzzed on 12 cores):
# the sanitizer's work, some three times release's. 240, about twice the worst.
qkvm_add_test(test_core_screen_watch SOURCES tests/test_screen_watch.cpp LIBRARIES qkvm_core qkvm_core_stand_in
    TIMEOUT 240)
# A Fingerbot paired with a Comet (rule 29): its presses in the board's hold, its word, its battery.
qkvm_add_test(test_core_kvmd_fingerbot SOURCES tests/test_kvmd_fingerbot.cpp tests/holds_clock.h
    LIBRARIES qkvm_core qkvm_core_stand_in)
target_compile_definitions(test_core_kvmd_fingerbot PRIVATE QKVM_TESTDATA="${CMAKE_SOURCE_DIR}/.testdata")
# A kvmd KVM's virtual media (A2): the state of its drive, kept as the web keeps it, and what is done to it.
qkvm_add_test(test_core_kvmd_media SOURCES tests/test_kvmd_media.cpp LIBRARIES qkvm_core qkvm_core_stand_in)
target_compile_definitions(test_core_kvmd_media PRIVATE QKVM_TESTDATA="${CMAKE_SOURCE_DIR}/.testdata")
# And an image carried there from this PC (A2): streamed from its file, one at a time, and nothing left of a cut.
# This PC's own wall as the place of its kvmd KVMs' virtual media (A2): what it holds to before a driver is asked.
qkvm_add_test(test_core_local_wall_media SOURCES tests/test_local_wall_media.cpp tests/far_away_file.h
    LIBRARIES qkvm_core qkvm_core_stand_in)
qkvm_add_test(test_core_kvmd_upload SOURCES tests/test_kvmd_upload.cpp tests/far_away_file.h LIBRARIES qkvm_core
    qkvm_core_stand_in)
qkvm_add_test(test_core_kvmd_input SOURCES tests/test_kvmd_input.cpp LIBRARIES qkvm_core)
qkvm_add_test(test_core_typed_keys SOURCES tests/test_typed_keys.cpp LIBRARIES qkvm_core)
qkvm_add_test(test_core_jetkvm_layouts SOURCES tests/test_jetkvm_layouts.cpp LIBRARIES qkvm_core)
qkvm_add_test(test_core_kvmd_live SOURCES tests/test_kvmd_live.cpp LIBRARIES qkvm_core qkvm_core_stand_in)
# Measured (2026-11-28): 85 to 91 s of the 120 it had, alone on the build box and on a test VM; 88 to 94 s with two
# copies at once on a test VM, 89 to 93 s on the build box beside another copy and other programs, 100 s under the
# address sanitizer on a test VM, 92 to 93 s with the held case's fifth row and the sign-in line's own line. The
# time is waited, not worked (about the same in every preset): the rate case counts six seconds of pictures in each of
# its three rows, the held case holds and settles in each of its five, the flood case is slow over a hundred pictures in
# each of four, and the silence and the video kept awake are waited out by the clock. Its limit was 180 then, the worst
# of those 56% of it. In a whole gate (2026-11-29) it took 178 s in debug, 177 in release and 142 under the address
# sanitizer, where three of the held case's rows failed and each waited out a quiet of half a minute: 99% of 180, so
# that one more such wait would have been ended with none of its words said. 300, room for those and the gate's load:
# since those rows were put right it takes 77 to 79 s alone on the build box, 80 to 91 s there under the address
# sanitizer (2026-11-29), 89 to 95 s on the ARM test PC, and on a test VM 98 s in Debug, 107 under the sanitizer,
# the held case's pieces waiting a second and a half for their word (2026-12-01).
qkvm_add_test(test_core_kvmd_stream SOURCES tests/test_kvmd_stream.cpp tests/held_at.h tests/line_ends.h
    tests/line_ends.cpp LIBRARIES qkvm_core qkvm_core_stand_in ws2_32 TIMEOUT 300)
target_compile_definitions(test_core_kvmd_stream PRIVATE QKVM_TESTDATA="${CMAKE_SOURCE_DIR}/.testdata")
target_include_directories(test_core_kvmd_stream PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src") # (own_line_reply.h)
# Measured: 63 to 66 s in Debug and 83 s under the address sanitizer on the build box (2026-11-29), 89 s and 96 s on a
# test VM. A wait of its cases with the loop not turning is ended past a minute, most with words that it hung; one
# against a hang with the loop turning fails at 20 s, and Qt goes on for three times that, by its turns, not by the
# clock (some 75 s at the most). 300, room for two of either, as of two rows of a case (207 s on that VM, where a planted
# fault had two run their minute; at 120 the program was ended before all of their words were said).
qkvm_add_test(test_core_device_line SOURCES tests/test_device_line.cpp LIBRARIES qkvm_core TIMEOUT 300)
target_compile_definitions(test_core_device_line PRIVATE QKVM_TESTDATA="${CMAKE_SOURCE_DIR}/.testdata")
target_include_directories(test_core_device_line PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src") # (line_threads.h)
# Every kind of device line while Windows judges its certificate and waits for a signer far away, and the program's
# end meanwhile (the program started again, twice). Windows gives a far signer some 15 s a place, which a case that
# goes wrong waits out for each line in turn: 240.
qkvm_add_test(test_core_device_line_tls
    SOURCES tests/test_device_line_tls.cpp tests/signer_far_away.h tests/signer_far_away.cpp
    LIBRARIES qkvm_core qkvm_core_stand_in TIMEOUT 240)
target_compile_definitions(test_core_device_line_tls PRIVATE QKVM_TESTDATA="${CMAKE_SOURCE_DIR}/.testdata")
target_include_directories(test_core_device_line_tls PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src") # (line_threads.h)
# A server's own screen against a controller's console by hand, which sends frames the tests' own writer makes, in
# three programs by area, sharing server_screen_wall.h: the console's session and its manners; keys, the pointer and
# typings over it; the same behind what waits to leave. One program of them all came to 92.2 to 93.5 s in gate 35's
# three runs (of the default 120) and 106 s alone in Debug, as much under the address sanitizer, once the reading off
# the interface thread came with its measuring rows (d635a0e5, d011ded0), and had 200 until it was split. Split, alone
# in Debug on the loaded slow cores (2026-11-13): 57.6 to 62.5 s, 17.5 s and 33.4 s; the default 120 for each. With
# part 4's second reading: 56.7, 17.7 and 64.8 s in Debug, 65.4, 19.0 and 71.7 s under the address sanitizer.
foreach(part server_screen server_screen_input server_screen_backlog)
    qkvm_add_test(test_core_${part} SOURCES tests/test_${part}.cpp tests/server_screen_wall.h
        tests/ami_console_by_hand.h LIBRARIES qkvm_core qkvm_core_stand_in)
    target_include_directories(test_core_${part} PRIVATE "${CMAKE_SOURCE_DIR}/bmc/tests")
    target_compile_definitions(test_core_${part} PRIVATE QKVM_TESTDATA="${CMAKE_SOURCE_DIR}/.testdata")
endforeach()
qkvm_add_test(test_core_server_live SOURCES tests/test_server_live.cpp tests/ami_console_by_hand.h
    LIBRARIES qkvm_core qkvm_core_stand_in)
target_include_directories(test_core_server_live PRIVATE "${CMAKE_SOURCE_DIR}/bmc/tests")
# OpenBMC's console (RFB over /kvm/0) against a stand-in on this PC's loopback address; its JPEGs made with Qt's own.
# (Its share and deadline tests wait out pauses, and its stream runs a minute. Measured on a builder VM with seven to
# nine other programs beside it (2026-12-26, 83 cases): 259 s in Debug, 199 s in Release, 250 s under the address
# sanitizer. 600, some 2.3 times the most.)
qkvm_add_test(test_core_rfb_screen SOURCES tests/test_rfb_screen.cpp tests/rfb_console_by_hand.h tests/vnc_by_hand.h
    LIBRARIES qkvm_core qkvm_core_stand_in Qt6::Gui TIMEOUT 600)
target_include_directories(test_core_rfb_screen PRIVATE "${CMAKE_SOURCE_DIR}/rfb/tests")
# The JPEG walk's exhaustive reading, and real JPEGs through the reader, a program of its own (round-5 review MEDIUM
# 1). Measured as above: 77 s in Debug, 44 s in Release, 158 s under the address sanitizer. 400, some 2.5 times the
# most.
qkvm_add_test(test_core_rfb_screen_sweeps SOURCES tests/test_rfb_screen_sweeps.cpp tests/rfb_screen_sweep_inputs.h
    LIBRARIES qkvm_core Qt6::Gui TIMEOUT 400)
target_include_directories(test_core_rfb_screen_sweeps PRIVATE "${CMAKE_SOURCE_DIR}/rfb/tests")
qkvm_add_test(test_core_live_link SOURCES tests/test_live_link.cpp LIBRARIES qkvm_core qkvm_core_stand_in)
target_compile_definitions(test_core_live_link PRIVATE QKVM_TESTDATA="${CMAKE_SOURCE_DIR}/.testdata")
target_include_directories(test_core_live_link PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src") # (line_threads.h)
# (Walls of made-up KVMs, many of them waiting for one that is slow or away: more than two minutes
# under the address sanitizer.) Measured: 131.3 to 168.8 s in gate 32's three runs; 209 s alone in Debug once the
# twins' third look and the viewer's road came in (7935c55, 1c716a7), so about 256 s to be expected for the
# sanitizer's. 420, about 64% above that. Since (2026-11-27, 196 cases): 334 s on the quiet build box and 345 s on
# a test VM in Debug, 376 s in Release on the box (2026-11-18) and 379 s in Debug on the loaded box (past 85% of 420, which
# the gate refuses); and slower still: 433 s under the address sanitizer on the box (2026-11-18, 176 cases) and 419.5 s
# in Debug on the Arm test PC, four programs at once with real windows (leg25b). Its wait for an answer turns the loop
# since (2026-11-27, turnUntil in place of Qt's 10 ms sleeps between turns): 296 s on the box, 290 s and 293 s
# on two test VMs, two of them at once, and 318 s under the address sanitizer on the box. The rest is the cases' own pacing,
# which is what they hold: the wall's askings some 1.5 to 2.5 s apart (a twin held back is watched across several: 57 s
# for the three rows of aHeldBackJetKvmStaysHeld...), its windows of 6 s, the look bound of the walls of 64 (35 s for
# two rows). 540: the worst seen before (433 s under the address sanitizer) at 80%, the worst since at 59%.
qkvm_add_test(test_core_local_wall SOURCES tests/test_local_wall.cpp LIBRARIES qkvm_core qkvm_core_stand_in qkvm_webrtc qkvm_clips
    TIMEOUT 650)
target_compile_definitions(test_core_local_wall PRIVATE QKVM_TESTDATA="${CMAKE_SOURCE_DIR}/.testdata")
# (A JetKVM's viewer by hand beside it, M6 2g: more sections than an object file holds by default.)
target_compile_options(test_core_local_wall PRIVATE /bigobj)
# A server's controller on this PC's own wall (M7 1b-i), against RedfishByHand: added, known by its numbers and
# never by its certificate, its card, its buttons, and its sessions given back at the program's end.
# And from a wall's file (M7 1b-ii).
qkvm_add_test(test_core_wall_servers SOURCES tests/test_wall_servers.cpp tests/exchange_by_hand.h
    LIBRARIES qkvm_core qkvm_core_stand_in TIMEOUT 300)
target_compile_definitions(test_core_wall_servers PRIVATE QKVM_TESTDATA="${CMAKE_SOURCE_DIR}/.testdata"
    QKVM_EXPORT_EXAMPLES="${CMAKE_CURRENT_SOURCE_DIR}/tests/data/export")
# A server's own screen on this PC's wall (M7 1c), against RedfishByHand with AmiConsoleByHand at its /kvm: the card's
# still, the live window, keys and text from the menu, and the console's manners. (Its own program: these wait out the
# console's times.)
qkvm_add_test(test_core_wall_server_screens SOURCES tests/test_wall_server_screens.cpp tests/ami_console_by_hand.h
    LIBRARIES qkvm_core qkvm_core_stand_in TIMEOUT 300)
target_include_directories(test_core_wall_server_screens PRIVATE "${CMAKE_SOURCE_DIR}/bmc/tests" "${CMAKE_SOURCE_DIR}/rfb/tests")
target_compile_definitions(test_core_wall_server_screens PRIVATE QKVM_TESTDATA="${CMAKE_SOURCE_DIR}/.testdata")
qkvm_add_test(test_core_multipart_pictures SOURCES tests/test_multipart_pictures.cpp LIBRARIES qkvm_core)
# The saved actions of this PC's own wall: the rules for what is typed in, their texts in the
# secret store, and their runs against made-up KVMs. One test of them meets Windows' own store,
# under a name of the test's own.
qkvm_add_test(test_core_own_actions SOURCES tests/test_own_actions.cpp LIBRARIES qkvm_core qkvm_core_stand_in)
qkvm_add_test(test_core_scrypt SOURCES tests/test_scrypt.cpp LIBRARIES qkvm_core)
# VNC authentication's answer (Windows' own DES) against published vectors.
qkvm_add_test(test_core_vnc_auth SOURCES tests/test_vnc_auth.cpp LIBRARIES qkvm_core)
# A VNC server of this PC's own wall, against VNC servers by hand on this PC's loopback address.
qkvm_add_test(test_core_vnc_device SOURCES tests/test_vnc_device.cpp tests/vnc_by_hand.h tests/busy_far_end.h
    LIBRARIES qkvm_core qkvm_core_stand_in)
target_include_directories(test_core_vnc_device PRIVATE "${CMAKE_SOURCE_DIR}/rfb/tests")
target_compile_definitions(test_core_vnc_device PRIVATE QKVM_TESTDATA="${CMAKE_SOURCE_DIR}/.testdata")
# Adding a VNC server, changing one and reviewing its certificate, against VNC servers by hand.
qkvm_add_test(test_core_vnc_adding
    SOURCES tests/test_vnc_adding.cpp tests/live_on_the_wall.h tests/vnc_by_hand.h tests/busy_far_end.h
    tests/signer_far_away.h tests/signer_far_away.cpp
    LIBRARIES qkvm_core qkvm_core_stand_in)
target_include_directories(test_core_vnc_adding PRIVATE "${CMAKE_SOURCE_DIR}/rfb/tests")
target_compile_definitions(test_core_vnc_adding PRIVATE QKVM_TESTDATA="${CMAKE_SOURCE_DIR}/.testdata")
# The stand-in Intel AMT engine the AMT driver is to be held to (docs/amt-design.md section 6), against itself: each
# thing it does and each fault it can be told to have, on this PC's loopback address, its screen read by the program's
# own RFB reader. (The program meets it in test_core_amt_asker, test_core_amt_adding and the wall's tests.)
qkvm_add_test(test_core_amt_by_hand SOURCES tests/test_amt_by_hand.cpp tests/amt_by_hand.h
    LIBRARIES qkvm_core qkvm_core_stand_in)
target_include_directories(test_core_amt_by_hand PRIVATE "${CMAKE_SOURCE_DIR}/rfb/tests")
target_compile_definitions(test_core_amt_by_hand PRIVATE QKVM_TESTDATA="${CMAKE_SOURCE_DIR}/.testdata")
# A PC with Intel AMT on this PC's own wall: its card as the settings keep it, against a fixture of it as stored
# (tests/data/amt), and what a version that does not read it makes of it.
qkvm_add_test(test_core_local_wall_amt
    SOURCES tests/test_local_wall_amt.cpp tests/live_on_the_wall.h tests/memory_secrets.h tests/amt_by_hand.h
    LIBRARIES qkvm_core qkvm_core_stand_in)
target_include_directories(test_core_local_wall_amt PRIVATE "${CMAKE_SOURCE_DIR}/rfb/tests")
target_compile_definitions(test_core_local_wall_amt PRIVATE QKVM_AMT_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/tests/data/amt")
# An engine's WS-Management questions and its Digest sign-ins, against the stand-in with each fault of the design's
# step 2 (docs/amt-design.md section 5); and what an engine said, read (amt_answers.h).
qkvm_add_test(test_core_amt_asker SOURCES tests/test_amt_asker.cpp tests/amt_by_hand.h tests/memory_secrets.h
    LIBRARIES qkvm_core qkvm_core_stand_in)
target_include_directories(test_core_amt_asker PRIVATE "${CMAKE_SOURCE_DIR}/rfb/tests")
target_compile_definitions(test_core_amt_asker PRIVATE QKVM_TESTDATA="${CMAKE_SOURCE_DIR}/.testdata")
# A PC's Intel AMT engine on this PC's own wall: its power and how it is, which PC answers before every command, and its
# questions in order (docs/amt-design.md section 5, step 3), against the stand-in with each fault the step names. (Some
# of it waits for a switch-on that never comes, or for a shutdown. Its limit is measured, as the gate's time margins
# ask, F2: 181.8, 184.5 and 192.1 s of 240 in gate int030l's release, debug and address sanitizer runs, and 174 to 206 s
# on the builder VMs at 90 to 97 cases, about the same in every preset: the time is waited, not worked. 400, about
# twice the worst.)
qkvm_add_test(test_core_amt_device SOURCES tests/test_amt_device.cpp tests/amt_by_hand.h TIMEOUT 400
    LIBRARIES qkvm_core qkvm_core_stand_in)
target_include_directories(test_core_amt_device PRIVATE "${CMAKE_SOURCE_DIR}/rfb/tests")
# A PC's Intel AMT engine started into its BIOS setup from this PC's own wall (docs/amt-design.md section 5, step 7), and
# its note beside the settings (section 9, item 3), against the stand-in with each fault of the step. (Some 100 s on
# vm16, in debug and under the address sanitizer alike; each function timed once, none past 14 s over all its rows,
# the waits its cases make on purpose taken on the driver's own clock where they were seconds: 240.)
qkvm_add_test(test_core_amt_setup SOURCES tests/test_amt_setup.cpp tests/amt_by_hand.h TIMEOUT 300
    LIBRARIES qkvm_core qkvm_core_stand_in)
target_include_directories(test_core_amt_setup PRIVATE "${CMAKE_SOURCE_DIR}/rfb/tests")
# The screen of a PC with Intel AMT on this PC's own wall: its stills, its live, keys, its three views and its KVM switch,
# and no session where its PC would show a consent code (the design's step 5, and step 9's refusal), against the
# stand-in with each fault of the step: each step of Intel's handshake held, late and cut, another viewer, another
# engine, the PC starting, the engine's own time for a session.
# (Some 330 s in debug on vm16.)
qkvm_add_test(test_core_amt_screen SOURCES tests/test_amt_screen.cpp tests/amt_by_hand.h tests/busy_far_end.h
    TIMEOUT 700
    LIBRARIES qkvm_core qkvm_core_stand_in)
target_include_directories(test_core_amt_screen PRIVATE "${CMAKE_SOURCE_DIR}/rfb/tests")
target_compile_definitions(test_core_amt_screen PRIVATE QKVM_TESTDATA="${CMAKE_SOURCE_DIR}/.testdata")
# A PC with Intel AMT added, changed and found by a search (the design's step 4, docs/amt-design.md section 5): its
# engine asked with no password, at its TLS port or its plain one by the web's rule, and which PC it is told once
# signed in; against the stand-in with each fault of the step, and a search's probes made up. (A refused line takes some
# two seconds on Windows for each adding. Its limit is measured, as the gate's time margins ask, F2: 220.7, 226.4 and
# 236.5 s of 300 in gate int030l's release, debug and address sanitizer runs, and 171 to 291 s on the builder VMs at 73
# to 93 cases, about the same in every preset and growing with its cases: the time is waited, not worked. 600, about
# twice the worst.)
qkvm_add_test(test_core_amt_adding
    SOURCES tests/test_amt_adding.cpp tests/amt_by_hand.h tests/memory_secrets.h tests/held_in_the_clear.h
    tests/held_in_the_clear.cpp
    LIBRARIES qkvm_core qkvm_core_stand_in ws2_32 TIMEOUT 750)
target_include_directories(test_core_amt_adding PRIVATE "${CMAKE_SOURCE_DIR}/rfb/tests")
target_compile_definitions(test_core_amt_adding PRIVATE QKVM_TESTDATA="${CMAKE_SOURCE_DIR}/.testdata")
# The step 6 kit (docs/amt-step6.md): the program's own AMT code against a real PC's engine, named by QKVM_AMT_REAL, and
# what the engine does written down item by item; skipped where no PC is named. Proved against two stand-ins in every
# run: every read, a trace without a secret, nothing done unasked, each act's one command. (900: a real run's longest
# act, a start into BIOS setup watched five minutes, under CTest.)
qkvm_add_test(test_core_amt_real SOURCES tests/test_amt_real.cpp tests/amt_by_hand.h
    LIBRARIES qkvm_core qkvm_core_stand_in TIMEOUT 900)
target_include_directories(test_core_amt_real PRIVATE "${CMAKE_SOURCE_DIR}/rfb/tests")
target_compile_definitions(test_core_amt_real PRIVATE QKVM_TESTDATA="${CMAKE_SOURCE_DIR}/.testdata")
qkvm_add_test(test_core_sealing SOURCES tests/test_sealing.cpp tests/windows_gcm_by_hand.h LIBRARIES qkvm_core)
qkvm_add_test(test_core_server_types SOURCES tests/test_server_types.cpp LIBRARIES qkvm_core)
# Open in's rule beside the web's own answers (tests/data/open-in-web.json: what its open_in.checked kept or said of
# each row, written by running it).
qkvm_add_test(test_core_open_in SOURCES tests/test_open_in.cpp LIBRARIES qkvm_core)
target_compile_definitions(test_core_open_in
    PRIVATE QKVM_OPEN_IN_WEB="${CMAKE_CURRENT_SOURCE_DIR}/tests/data/open-in-web.json")
# A hundred and fifty questions to a made-up server, a good many of which wait out a time limit of
# the client's (a picture that is too slow, an answer that dribbles): two minutes and more.
# (200.77 to 205.13 s on 2026-10-26, and some 20 s more since the proxy test: 400. At 135 cases, with the seventh
# re-check of the outside review of 0.2.1: 341 to 351 s in gate int1202q's three builds: 600, some 70% above.)
qkvm_add_test(test_core_server_client
    SOURCES tests/test_server_client.cpp tests/signer_far_away.h tests/signer_far_away.cpp tests/held_at.h
    tests/line_ends.h tests/line_ends.cpp tests/slow_way.h
    LIBRARIES qkvm_core qkvm_core_stand_in ws2_32 TIMEOUT 750)
target_compile_definitions(test_core_server_client PRIVATE QKVM_TESTDATA="${CMAKE_SOURCE_DIR}/.testdata")
# (Its cases make more sections than an object file holds by default.)
target_compile_options(test_core_server_client PRIVATE /bigobj)
# Over plain HTTP each connection to a server is held to what answers on it: a password, a session, an action or a file
# goes only on one on which a qKVM has just said so itself, and whatever takes its address is handed nothing.
qkvm_add_test(test_core_server_hold SOURCES tests/test_server_hold.cpp LIBRARIES qkvm_core qkvm_core_stand_in)
target_include_directories(test_core_server_hold PRIVATE src)
# Those connections by themselves (ServerLines): where they go, and when one is kept.
qkvm_add_test(test_core_server_lines SOURCES tests/test_server_lines.cpp LIBRARIES qkvm_core qkvm_core_stand_in)
target_include_directories(test_core_server_lines PRIVATE src)
# Start into BIOS setup is given four minutes, as the page gives it: its one test waits 160 s for an answer (more than
# an action's 150), so it has a program of its own. 300, about 85% above that.
qkvm_add_test(test_core_server_client_setup SOURCES tests/test_server_client_setup.cpp
    LIBRARIES qkvm_core qkvm_core_stand_in TIMEOUT 300)
# How long a server asks to be left alone (Retry-After) at a sign-in, a live picture and a history read, the history
# one read at a time, and a picture as large as the server's: rows that wait a second or two each.
qkvm_add_test(test_core_server_client_turns SOURCES tests/test_server_client_turns.cpp
    LIBRARIES qkvm_core qkvm_core_stand_in)
# A sign-in in the browser (0.5.0): what a server answers held to its shape, the page a browser is sent to, the verifier,
# and the two calls, over plain HTTP and over HTTPS with a certificate that changes on the way.
qkvm_add_test(test_core_server_client_handoff SOURCES tests/test_server_client_handoff.cpp tests/slow_way.h
    LIBRARIES qkvm_core qkvm_core_stand_in)
target_compile_definitions(test_core_server_client_handoff PRIVATE QKVM_TESTDATA="${CMAKE_SOURCE_DIR}/.testdata")
# A machine's virtual media through a server: its list, a mount, an unmount, a deletion.
qkvm_add_test(test_core_server_client_media SOURCES tests/test_server_client_media.cpp
    LIBRARIES qkvm_core qkvm_core_stand_in)
# What acts on a machine goes only to a server that says it is 0.4.0 or later: each kind of it, refused for a server
# before 0.4.0, one that says no version or one that cannot be read, and a pre-release of 0.4.0, with nothing sent; and
# sent as ever to 0.4.0 and later.
qkvm_add_test(test_core_server_client_older SOURCES tests/test_server_client_older.cpp
    LIBRARIES qkvm_core qkvm_core_stand_in)
# The released API as data (tests/data/api_v1.json, api_v1-from.txt): every request the client can send is
# one it promises, as it is sent, and every code of a server's the program treats specially is one it lists; the
# client's own source and the views' that read a server's answers are looked through for that.
qkvm_add_test(test_core_server_api SOURCES tests/test_server_api.cpp LIBRARIES qkvm_core qkvm_core_stand_in)
target_compile_definitions(test_core_server_api PRIVATE QKVM_API_V1="${CMAKE_CURRENT_SOURCE_DIR}/tests/data/api_v1.json"
    QKVM_SOURCES="${CMAKE_SOURCE_DIR}")
# An image carried through a server, streamed from its file: uploads that take seconds each, and a quarter of a
# gigabyte through a stand-in that takes it as fast as it comes. 300 s.
qkvm_add_test(test_core_server_client_upload SOURCES tests/test_server_client_upload.cpp
    LIBRARIES qkvm_core qkvm_core_stand_in TIMEOUT 300)
# A file read on a thread of its own for an upload: opened, measured and read there, no more held than it may read
# ahead, read again from where it is moved to, and let go of without waiting for a read that does not come back.
qkvm_add_test(test_core_read_ahead SOURCES tests/test_read_ahead.cpp LIBRARIES qkvm_core)
# (Some 60 s in a gate, and past two minutes in gate d050g12: it was in the largest wall there is then, a file of 40 MB
# written and read back, 37 to 39 s of the program's 84 beside a gate at work.)
qkvm_add_test(test_core_settings SOURCES tests/test_settings.cpp tests/exchange_by_hand.h tests/deny_this_user.h
    LIBRARIES qkvm_core TIMEOUT 300)
target_compile_definitions(test_core_settings
    PRIVATE QKVM_EXPORT_EXAMPLES="${CMAKE_CURRENT_SOURCE_DIR}/tests/data/export")
qkvm_add_test(test_core_strict_json SOURCES tests/test_strict_json.cpp LIBRARIES qkvm_core)
# Whom a certificate has to be made out to at an IPv6 address: every kind of line, at ::1 and 127.0.0.1, against
# certificates that Windows signs as the test runs, with a maker's key of the test's own (ncrypt, crypt32).
qkvm_add_test(test_core_address_certificates SOURCES tests/test_address_certificates.cpp
    LIBRARIES qkvm_core qkvm_core_stand_in ncrypt crypt32 TIMEOUT 240)
target_compile_definitions(test_core_address_certificates PRIVATE QKVM_TESTDATA="${CMAKE_SOURCE_DIR}/.testdata")
# The choice of TLS is made once for a whole process: each order of things that is to be tried
# has a program of its own.
qkvm_add_test(test_core_tls SOURCES tests/test_tls.cpp LIBRARIES qkvm_core qkvm_core_stand_in)
target_compile_definitions(test_core_tls PRIVATE QKVM_TESTDATA="${CMAKE_SOURCE_DIR}/.testdata")
# Whether a certificate taken on Windows' word was revoked: makers, certificates and lists made as the test runs, in
# memory, the lists served at this PC's own address. No store of the machine has any of it.
# 239 s under the address sanitizer in 0.6.0's first whole gate, three others beside it (2026-12-24); in debug 198 s
# with four beside it. 400, two thirds above the worst.
qkvm_add_test(test_core_certificate_revocation
    SOURCES tests/test_certificate_revocation.cpp tests/certificates_by_hand.h tests/revocation_by_hand.h
    tests/slow_way.h
    LIBRARIES qkvm_core qkvm_core_stand_in bcrypt TIMEOUT 400)
target_include_directories(test_core_certificate_revocation PRIVATE src)
# (A certificate a device makes for itself is one of the tests' own.)
target_compile_definitions(test_core_certificate_revocation PRIVATE QKVM_TESTDATA="${CMAKE_SOURCE_DIR}/.testdata")
qkvm_add_test(test_core_tls_other_first
    SOURCES tests/test_tls_other_first.cpp LIBRARIES qkvm_core qkvm_core_stand_in)
# Where this PC's Qt has no TLS but Windows' own, that program can show nothing and skips all it
# has, which Qt Test ends as a success. It is not one: ctest is told to say that the test did not
# run ("Skipped", and its name among those that did not run), and not to count it as passed.
set_tests_properties(test_core_tls_other_first PROPERTIES
    SKIP_REGULAR_EXPRESSION "SKIP   : TestTlsOtherFirst::initTestCase")
qkvm_add_test(test_core_windows_auto_start SOURCES tests/test_windows_auto_start.cpp LIBRARIES qkvm_core)
qkvm_add_test(test_core_windows_secrets SOURCES tests/test_windows_secrets.cpp LIBRARIES qkvm_core)
# This PC's wall and the wall as a file: a file's KVMs laid out and taken, each asked what it is
# before its password goes anywhere (against made-up KVMs, and things that are none), and the
# wall written to a file. Some sixty tests, a good many of which wait for a KVM to be asked.
qkvm_add_test(test_core_wall_exchange
    SOURCES tests/test_wall_exchange.cpp tests/exchange_by_hand.h LIBRARIES qkvm_core qkvm_core_stand_in
    TIMEOUT 300)
target_compile_definitions(test_core_wall_exchange PRIVATE
    QKVM_EXPORT_EXAMPLES="${CMAKE_CURRENT_SOURCE_DIR}/tests/data/export"
    QKVM_TESTDATA="${CMAKE_SOURCE_DIR}/.testdata")
# (Its cases make more sections than an object file holds by default, since the guests of one Proxmox known one way,
# 7-C1, and a PC both ways, 3-V1.)
target_compile_options(test_core_wall_exchange PRIVATE /bigobj)
qkvm_add_test(test_core_wall_feed_local SOURCES tests/test_wall_feed_local.cpp LIBRARIES qkvm_core qkvm_core_stand_in)
qkvm_add_test(test_core_wall_feed SOURCES tests/test_wall_feed.cpp LIBRARIES qkvm_core qkvm_core_stand_in)

qkvm_add_test(test_core_h264_rtp SOURCES tests/test_h264_rtp.cpp LIBRARIES qkvm_core)
qkvm_add_test(test_core_picture_box SOURCES tests/test_picture_box.cpp LIBRARIES qkvm_core)
# The offering side a JetKVM takes, against a peer that plays the device on 127.0.0.1 (M6 2e).
qkvm_add_test(test_core_webrtc_offer SOURCES tests/test_webrtc_offer.cpp tests/jetkvm_peer_by_hand.h tests/film_sender.h
    LIBRARIES qkvm_core qkvm_webrtc qkvm_clips TIMEOUT 180)
target_compile_definitions(test_core_webrtc_offer PRIVATE QKVM_TESTDATA="${CMAKE_SOURCE_DIR}/.testdata")
# (judgeAddress, the one rule for a far end's address, read where it is made: rtc_sdp.h is the core's own.)
target_include_directories(test_core_webrtc_offer PRIVATE src)
# One WebRTC session to a JetKVM, against a JetKVM by hand and its viewer on 127.0.0.1 (M6 2f).
qkvm_add_test(test_core_jetkvm_connection SOURCES tests/test_jetkvm_connection.cpp tests/jetkvm_viewer_by_hand.h
    tests/jetkvm_by_hand.h tests/jetkvm_peer_by_hand.h tests/film_sender.h tests/revocation_by_hand.h
    LIBRARIES qkvm_core qkvm_core_stand_in qkvm_webrtc qkvm_clips bcrypt TIMEOUT 240)
target_compile_definitions(test_core_jetkvm_connection PRIVATE QKVM_TESTDATA="${CMAKE_SOURCE_DIR}/.testdata")
# A JetKVM's one viewer: its cards, its windows, one connection across its drivers, giving it back, how it is,
# and stepping aside (M6 2g), against a JetKVM by hand and its viewer on 127.0.0.1.
qkvm_add_test(test_core_jetkvm_live SOURCES tests/test_jetkvm_live.cpp tests/jetkvm_viewer_by_hand.h
    tests/jetkvm_by_hand.h tests/jetkvm_peer_by_hand.h tests/film_sender.h
    LIBRARIES qkvm_core qkvm_core_stand_in qkvm_webrtc qkvm_clips TIMEOUT 300)
target_compile_definitions(test_core_jetkvm_live PRIVATE QKVM_TESTDATA="${CMAKE_SOURCE_DIR}/.testdata")
# Keys and the mouse to a JetKVM (its hidrpc channel, JSON-RPC where that does not answer, and the letting go), against
# a JetKVM by hand whose keyboard and mice are kept as the computer behind it has them (P4, c2).
qkvm_add_test(test_core_jetkvm_keys SOURCES tests/test_jetkvm_keys.cpp tests/jetkvm_viewer_by_hand.h
    tests/jetkvm_by_hand.h tests/jetkvm_peer_by_hand.h tests/film_sender.h
    LIBRARIES qkvm_core qkvm_core_stand_in qkvm_webrtc qkvm_clips TIMEOUT 300)
target_compile_definitions(test_core_jetkvm_keys PRIVATE QKVM_TESTDATA="${CMAKE_SOURCE_DIR}/.testdata")
# What else is done to a JetKVM (power and reset by its ATX extension, a restart, Wake-on-LAN, its jiggler) and what it
# says it can, against the JetKVM by hand (P4, c2).
qkvm_add_test(test_core_jetkvm_actions SOURCES tests/test_jetkvm_actions.cpp tests/jetkvm_viewer_by_hand.h
    tests/jetkvm_by_hand.h tests/jetkvm_peer_by_hand.h tests/film_sender.h
    LIBRARIES qkvm_core qkvm_core_stand_in qkvm_webrtc qkvm_clips)
target_compile_definitions(test_core_jetkvm_actions PRIVATE QKVM_TESTDATA="${CMAKE_SOURCE_DIR}/.testdata")
# A JetKVM's virtual media (A3): its own image storage, one image in its drive as a CD-ROM drive or a disk, read-only,
# over the connection its card holds, and through this PC's own wall; against the JetKVM by hand and its storage.
qkvm_add_test(test_core_jetkvm_media SOURCES tests/test_jetkvm_media.cpp tests/jetkvm_viewer_by_hand.h
    tests/jetkvm_by_hand.h tests/jetkvm_peer_by_hand.h tests/jetkvm_storage_by_hand.h tests/film_sender.h
    tests/memory_secrets.h LIBRARIES qkvm_core qkvm_core_stand_in qkvm_webrtc qkvm_clips TIMEOUT 300)
target_compile_definitions(test_core_jetkvm_media PRIVATE QKVM_TESTDATA="${CMAKE_SOURCE_DIR}/.testdata")
# And an image carried there from this PC (A3): opened over its connection, its bytes on a line of their own after it was
# asked which JetKVM it is, streamed from its file, one at a time, and nothing left of a cut. These wait for uploads.
qkvm_add_test(test_core_jetkvm_upload SOURCES tests/test_jetkvm_upload.cpp tests/jetkvm_viewer_by_hand.h
    tests/jetkvm_by_hand.h tests/jetkvm_peer_by_hand.h tests/jetkvm_storage_by_hand.h tests/film_sender.h
    tests/far_away_file.h tests/memory_secrets.h LIBRARIES qkvm_core qkvm_core_stand_in qkvm_webrtc qkvm_clips
    TIMEOUT 300)
target_compile_definitions(test_core_jetkvm_upload PRIVATE QKVM_TESTDATA="${CMAKE_SOURCE_DIR}/.testdata")
# (Its cases run until they have done what they are there to do, however slow the PC: a minute and a half in all on the
# build box, about a hundred seconds on a builder VM. The limit is there for a hang.)
qkvm_add_test(test_engine_native_video SOURCES tests/test_native_video.cpp tests/janus_by_hand.h tests/film_sender.h
    LIBRARIES qkvm_core qkvm_core_stand_in qkvm_webrtc qkvm_engine qkvm_clips TIMEOUT 300)
target_compile_definitions(test_engine_native_video PRIVATE QKVM_TESTDATA="${CMAKE_SOURCE_DIR}/.testdata")
# Whether the native video keeps up in real time: its hand-over, a second window's opening, and how long a window's
# wish that the pace refused waits. Judged by the clock, so run alone (RUN_SERIAL), never beside other test programs,
# where a busy PC's holding of the interface thread would be taken for a late program. (tools/test_review_guards.ps1
# holds it to RUN_SERIAL in every preset, from CTest's own list.)
qkvm_add_test(test_engine_native_video_realtime SOURCES tests/test_native_video_realtime.cpp tests/janus_by_hand.h
    tests/film_sender.h LIBRARIES qkvm_core qkvm_core_stand_in qkvm_webrtc qkvm_engine qkvm_clips)
target_compile_definitions(test_engine_native_video_realtime PRIVATE QKVM_TESTDATA="${CMAKE_SOURCE_DIR}/.testdata")
set_tests_properties(test_engine_native_video_realtime PROPERTIES RUN_SERIAL TRUE)

qkvm_add_test(test_core_video_diagnostics SOURCES tests/test_video_diagnostics.cpp LIBRARIES qkvm_core)
qkvm_add_test(test_core_updates SOURCES tests/test_updates.cpp tests/update_by_hand.h tests/deny_this_user.h
    LIBRARIES qkvm_core bcrypt TIMEOUT 180)
# (Its feeds signed by the release tools are read from tests/data: a release build trims the folder off __FILE__.)
target_compile_definitions(test_core_updates PRIVATE QKVM_TEST_SOURCES="${CMAKE_CURRENT_SOURCE_DIR}/tests")
# What the updater of a Setup copy runs in the tests, in Setup's place (no test runs a setup): it writes down how it
# was started and from which file, and ends. A Windows program, which shows nothing.
add_executable(qkvm-test-stand-in-setup WIN32 tests/stand_in_setup.cpp)
target_link_libraries(qkvm-test-stand-in-setup PRIVATE qkvm_build qkvm_test_quiet bcrypt)
set_target_properties(qkvm-test-stand-in-setup PROPERTIES AUTOMOC OFF AUTOUIC OFF AUTORCC OFF)
add_dependencies(test_core_updates qkvm-test-stand-in-setup)

qkvm_add_test(test_core_incidents SOURCES tests/test_incidents.cpp LIBRARIES qkvm_core)
# The quiet hours beside the web's own answers (tests/data/quiet-hours-web.json: which minutes of a week its quiet()
# in destinations.py held to be quiet, written by running it).
qkvm_add_test(test_core_quiet_hours SOURCES tests/test_quiet_hours.cpp LIBRARIES qkvm_core)
target_compile_definitions(test_core_quiet_hours
    PRIVATE QKVM_QUIET_HOURS_WEB="${CMAKE_CURRENT_SOURCE_DIR}/tests/data/quiet-hours-web.json")
# The firmware with publicly known holes: the web's own file (data/firmware_holes.json, which the program has in it) and
# its rows of devices and what is told of each (tests/data/firmware_holes_vectors.json, written by hand there).
qkvm_add_test(test_core_firmware_holes SOURCES tests/test_firmware_holes.cpp LIBRARIES qkvm_core)
target_compile_definitions(test_core_firmware_holes
    PRIVATE QKVM_FIRMWARE_HOLES="${CMAKE_CURRENT_SOURCE_DIR}/data/firmware_holes.json"
            QKVM_FIRMWARE_VECTORS="${CMAKE_CURRENT_SOURCE_DIR}/tests/data/firmware_holes_vectors.json")
# Who may change a copy's own folder, read from folders and files made with each kind of list of who may do what.
qkvm_add_test(test_core_folder_rights SOURCES tests/test_folder_rights.cpp LIBRARIES qkvm_core)
# (The files of the ZIP as it is published, laid out as it unpacks.)
target_compile_definitions(test_core_folder_rights PRIVATE
    QKVM_PUBLISHED_FILES="${CMAKE_SOURCE_DIR}/packaging/published-files.json")

# What the fuzz targets ever found (a crash, a hang, a promise broken), each input as bytes in the source, run through
# the very harness that found it (core/fuzz, rfb/fuzz, bmc/fuzz, base/fuzz), in every preset; and the input with which
# each found its canary, held to reaching that state still (DESIGN.md section 8).
qkvm_add_test(test_core_fuzz_found SOURCES tests/test_fuzz_found.cpp LIBRARIES qkvm_core qkvm_still_shape Qt6::Network)
# What an Intel AMT engine answers over WS-Management, and what its 401s say, made by chance and damaged every which
# way, the same at every run, through fuzz_amt's own harness (fuzz/fuzz_amt.h), which holds each read to its readers'
# promises and to a time of its own; built of the very sources that fuzz target is built of (L7).
qkvm_add_test(test_core_amt_fuzz SOURCES tests/test_amt_fuzz.cpp fuzz/fuzz_amt.h fuzz/fuzz_status.h src/amt_answers.cpp
    src/wiped.cpp LIBRARIES qkvm_base Qt6::Core bcrypt)
target_include_directories(test_core_amt_fuzz PRIVATE include src)
target_include_directories(test_core_fuzz_found PRIVATE src "${CMAKE_SOURCE_DIR}/bmc/include")
# The readers of what a KVM and a server answer, with every source they read with: one list for each fuzz target that has
# them compiled in, and for a test built of the very sources fuzz_kvmd is built of. Without qkvm_core, that test does not
# link in any preset where one is missing from the list, which only the gate's fuzz step saw before (d060g1: the status
# had begun to read a server's word of a firmware's holes).
set(qkvm_answer_readers src/kvmd_answers.cpp src/server_types.cpp src/firmware_holes.cpp src/strict_json.cpp
    src/open_in.cpp src/wiped.cpp)
qkvm_add_test(test_core_kvmd_fuzz SOURCES tests/test_kvmd_fuzz.cpp fuzz/fuzz_kvmd.h fuzz/fuzz_status.h
    ${qkvm_answer_readers} LIBRARIES qkvm_base Qt6::Core Qt6::Network)
target_include_directories(test_core_kvmd_fuzz PRIVATE include src)

# libFuzzer's targets of the readers here of what a device or a server sends that DESIGN.md section 8 names (the fuzz
# preset, which the gate runs:
# CMakeLists.txt, qkvm_add_fuzzer), each with the readers it reads with compiled into it again; and the seed maker,
# which makes every target's first inputs at build time (fuzz_seeds). The JetKVM's words, as its connection and its
# driver read them (src/jetkvm_words.cpp), by fuzz_jetkvm, with the program's own JSON reader (strict_json alone too)
# and its answer's description and addresses (rtc_sdp alone too); its pictures by h264_rtp. What an Intel AMT engine
# answers over WS-Management, and what its 401s say of how it is to be signed in to (src/amt_answers.cpp), by fuzz_amt,
# each read held to a time of its own (docs/amt-design.md, L7).
if(QKVM_FUZZ)
    set(qkvm_rfb_readers ../rfb/src/rfb.cpp ../rfb/src/inflate.cpp ../rfb/src/keysyms.cpp ../rfb/src/vnc_key.cpp)
    set(qkvm_fuzz_includes include src ../rfb/include ../bmc/include)
    qkvm_add_fuzzer(fuzz_rfb SOURCES fuzz/fuzz_rfb.cpp fuzz/fuzz_rfb.h ${qkvm_rfb_readers} src/jpeg_pixels.cpp
        INCLUDES ${qkvm_fuzz_includes} LIBRARIES qkvm_ffmpeg MAX_LEN 16384 MALLOC_MB 1024 SEEDS rfb)
    qkvm_add_fuzzer(fuzz_jpeg SOURCES fuzz/fuzz_jpeg.cpp fuzz/fuzz_jpeg.h src/jpeg_pixels.cpp
        INCLUDES ${qkvm_fuzz_includes} LIBRARIES qkvm_ffmpeg MAX_LEN 8192 MALLOC_MB 1024 SEEDS jpeg)
    qkvm_add_fuzzer(fuzz_vnc
        SOURCES fuzz/fuzz_vnc.cpp fuzz/fuzz_vnc.h ${qkvm_rfb_readers} src/rfb_reader.cpp src/vnc_auth.cpp src/wiped.cpp
            src/jpeg_pixels.cpp
        INCLUDES ${qkvm_fuzz_includes} LIBRARIES Qt6::Core qkvm_ffmpeg bcrypt MAX_LEN 16384 MALLOC_MB 1024 SEEDS vnc)
    qkvm_add_fuzzer(fuzz_redfish
        SOURCES fuzz/fuzz_redfish.cpp fuzz/fuzz_redfish.h src/redfish_answers.cpp ${qkvm_answer_readers}
        INCLUDES ${qkvm_fuzz_includes} LIBRARIES Qt6::Core Qt6::Network MAX_LEN 65536 MALLOC_MB 256 SEEDS redfish)
    qkvm_add_fuzzer(fuzz_kvmd
        SOURCES fuzz/fuzz_kvmd.cpp fuzz/fuzz_kvmd.h ${qkvm_answer_readers}
        INCLUDES ${qkvm_fuzz_includes} LIBRARIES Qt6::Core Qt6::Network MAX_LEN 65536 MALLOC_MB 256 SEEDS kvmd)
    qkvm_add_fuzzer(fuzz_kvmd_media
        SOURCES fuzz/fuzz_kvmd_media.cpp fuzz/fuzz_kvmd_media.h src/kvmd_media_answers.cpp
            ${qkvm_answer_readers}
        INCLUDES ${qkvm_fuzz_includes} LIBRARIES Qt6::Core Qt6::Network MAX_LEN 65536 MALLOC_MB 256 SEEDS kvmd_media)
    qkvm_add_fuzzer(fuzz_multipart
        SOURCES fuzz/fuzz_multipart.cpp fuzz/fuzz_multipart.h src/multipart_pictures.cpp ${qkvm_answer_readers}
        INCLUDES ${qkvm_fuzz_includes} LIBRARIES Qt6::Core Qt6::Network MAX_LEN 65536 MALLOC_MB 256 SEEDS multipart)
    qkvm_add_fuzzer(fuzz_strict_json SOURCES fuzz/fuzz_strict_json.cpp fuzz/fuzz_strict_json.h src/strict_json.cpp
        INCLUDES ${qkvm_fuzz_includes} LIBRARIES Qt6::Core MAX_LEN 65536 MALLOC_MB 256 SEEDS strict_json)
    qkvm_add_fuzzer(fuzz_rtc_sdp SOURCES fuzz/fuzz_rtc_sdp.cpp fuzz/fuzz_rtc_sdp.h src/rtc_sdp.cpp src/h264_rtp.cpp
        INCLUDES ${qkvm_fuzz_includes} LIBRARIES Qt6::Core Qt6::Network MAX_LEN 65536 MALLOC_MB 256 SEEDS rtc_sdp)
    qkvm_add_fuzzer(fuzz_h264_rtp SOURCES fuzz/fuzz_h264_rtp.cpp fuzz/fuzz_h264_rtp.h src/h264_rtp.cpp
        INCLUDES ${qkvm_fuzz_includes} LIBRARIES Qt6::Core MAX_LEN 65536 MALLOC_MB 256 SEEDS h264_rtp)
    qkvm_add_fuzzer(fuzz_jetkvm
        SOURCES fuzz/fuzz_jetkvm.cpp fuzz/fuzz_jetkvm.h src/jetkvm_words.cpp src/rtc_sdp.cpp src/h264_rtp.cpp
            ${qkvm_answer_readers}
        INCLUDES ${qkvm_fuzz_includes} LIBRARIES Qt6::Core Qt6::Network MAX_LEN 65536 MALLOC_MB 256 SEEDS jetkvm)
    qkvm_add_fuzzer(fuzz_amt SOURCES fuzz/fuzz_amt.cpp fuzz/fuzz_amt.h src/amt_answers.cpp src/wiped.cpp
        INCLUDES ${qkvm_fuzz_includes} LIBRARIES Qt6::Core bcrypt MAX_LEN 135168 MALLOC_MB 256 SEEDS amt)
endif()
# (The fuzz targets' ways in are compiled, not linked, in the other presets, and the seed maker is built in every preset
# and run only by the fuzz preset's fuzz_seeds: so the gate's clang-tidy reads each with the flags it is built with, as
# every other file of ours.)
if(NOT QKVM_FUZZ)
    add_library(qkvm_core_fuzz_ways_in OBJECT fuzz/fuzz_rfb.cpp fuzz/fuzz_jpeg.cpp fuzz/fuzz_vnc.cpp fuzz/fuzz_redfish.cpp
        fuzz/fuzz_kvmd.cpp fuzz/fuzz_kvmd_media.cpp fuzz/fuzz_multipart.cpp fuzz/fuzz_strict_json.cpp
        fuzz/fuzz_rtc_sdp.cpp fuzz/fuzz_h264_rtp.cpp fuzz/fuzz_jetkvm.cpp fuzz/fuzz_amt.cpp)
    target_include_directories(qkvm_core_fuzz_ways_in PRIVATE include src ../rfb/include ../bmc/include)
    target_link_libraries(qkvm_core_fuzz_ways_in PRIVATE qkvm_build qkvm_base qkvm_core qkvm_rfb qkvm_bmc qkvm_ffmpeg
        Qt6::Core Qt6::Network)
    set_target_properties(qkvm_core_fuzz_ways_in PROPERTIES AUTOMOC OFF AUTOUIC OFF AUTORCC OFF)
endif()
add_executable(qkvm-fuzz-seeds fuzz/make_seeds.cpp tests/rfb_screen_sweep_inputs.h)
target_include_directories(qkvm-fuzz-seeds PRIVATE include src ../rfb/include ../bmc/include ../rfb/tests ../bmc/tests)
target_compile_definitions(qkvm-fuzz-seeds PRIVATE QKVM_EXPORT_EXAMPLES="${CMAKE_CURRENT_SOURCE_DIR}/tests/data/export"
    QKVM_TESTDATA="${CMAKE_SOURCE_DIR}/.testdata")
target_link_libraries(qkvm-fuzz-seeds PRIVATE qkvm_build qkvm_base qkvm_bmc qkvm_amt Qt6::Core Qt6::Gui)
set_target_properties(qkvm-fuzz-seeds PROPERTIES AUTOMOC OFF AUTOUIC OFF AUTORCC OFF)
