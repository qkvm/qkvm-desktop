# Everything of the interface but main() is a library, so that tests can make view models and load
# screens without the program.
qt_add_library(qkvm_ui STATIC)
# Said before the module is made: afterwards it is too late, and the two would be ordinary types.
set_source_files_properties(qml/Theme.qml qml/Words.qml PROPERTIES QT_QML_SINGLETON_TYPE TRUE)
qt_add_qml_module(qkvm_ui
    URI Qkvm
    VERSION 1.0
    SOURCES
        about_model.h about_model.cpp
        details_view.h details_view.cpp
        alert_picture.h alert_picture.cpp
        alerts_view.h alerts_view.cpp
        quick_access.h quick_access.cpp
        workspaces_view.h workspaces_view.cpp
        app_lock.h app_lock.cpp
        own_actions_view.h own_actions_view.cpp
        actions_view.h actions_view.cpp
        application.h application.cpp
        package_check.h package_check.cpp
        installer_launcher.h installer_launcher.cpp
        installer/setup_launch.h installer/setup_launch.cpp
        installer/health_exchange.h installer/health_exchange.cpp
        installer/package_environment.h installer/package_environment.cpp
        bulk_run.h bulk_run.cpp
        add_kvm_view.h add_kvm_view.cpp
        control.h control.cpp
        control_view.h control_view.cpp
        edit_kvm_view.h edit_kvm_view.cpp
        discovery_view.h discovery_view.cpp
        file_door.h file_door.cpp
        files_view.h files_view.cpp
        key_source.h
        win/leave_key.h
        keys_kept.h keys_kept.cpp
        live_picture.h live_picture.cpp
        shared_live.h shared_live.cpp
        screen_capture.h screen_capture.cpp
        screen_shrink.h screen_shrink.cpp
        relative_pointer.h relative_pointer.cpp
        look.h look.cpp
        machine_actions.h machine_actions.cpp
        machine_menu.h machine_menu.cpp
        media_view.h media_view.cpp
        mark.h mark.cpp
        merged_wall.h merged_wall.cpp
        notices.h notices.cpp
        own_files_view.h own_files_view.cpp
        own_kvms_view.h own_kvms_view.cpp
        own_wall.h own_wall.cpp
        program_end.h program_end.cpp
        pc_source.h pc_source.cpp
        server_session.h server_session.cpp
        server_source.h server_source.cpp
        browser_sign_in.h browser_sign_in.cpp
        session_view.h session_view.cpp
        settings_view.h settings_view.cpp
        updates_view.h updates_view.cpp
        source.h source.cpp
        tray.h tray_state.cpp
        tray_keeper.h tray_keeper.cpp
        video_host.h video_host.cpp
        video_tile.h video_tile.cpp
        wall_cards.h wall_cards.cpp
        wall_choices.h wall_choices.cpp
        wall_key.h
        wall_machines.h wall_machines.cpp
        wall_pace.h wall_pace.cpp
        wall_model.h wall_model.cpp
        wall_news.h wall_news.cpp
        wall_screen.h wall_screen.cpp
        wall_teller.h wall_teller.cpp
        wall_windows.h wall_windows.cpp
        wall_view.h wall_view.cpp
        picture_scale.h picture_scale.cpp
        win/display_awake.h win/display_awake.cpp
        win/hand_over_end.h win/hand_over_end.cpp
        win/last_end.h win/last_end.cpp
        win/own_temp.h win/own_temp.cpp
        win/setup_wait.h win/setup_wait.cpp
        win/shell_start.h win/shell_start.cpp
        win/cache_paths.h win/cache_paths.cpp
        win/crash_report.h win/crash_report.cpp
        win/file_dialogs.h win/file_dialogs.cpp
        win/keyboard_hook.h win/keyboard_hook.cpp
        win/pointer_capture.h win/pointer_capture.cpp
        win/quit_requests.h win/quit_requests.cpp
        win/profile_lock.h win/profile_lock.cpp
        win/show_file.h win/show_file.cpp
        win/single_instance.h win/single_instance.cpp
        win/tray.cpp
        win/unfinished_update.h win/unfinished_update.cpp
        window_keeper.h window_keeper.cpp
    QML_FILES
        qml/Main.qml
        qml/Theme.qml
        qml/Words.qml
        qml/controls/ActionButton.qml
        qml/controls/Block.qml
        qml/controls/Button.qml
        qml/controls/Check.qml
        qml/controls/ConsoleAction.qml
        qml/controls/ConsoleOverflow.qml
        qml/controls/Chip.qml
        qml/controls/Choice.qml
        qml/controls/Dialog.qml
        qml/controls/Field.qml
        qml/controls/Filters.qml
        qml/controls/Footnote.qml
        qml/controls/Glow.qml
        qml/controls/Icon.qml
        qml/controls/Intro.qml
        qml/controls/Line.qml
        qml/controls/ListRow.qml
        qml/controls/Listed.qml
        qml/controls/Mark.qml
        qml/controls/Menu.qml
        qml/controls/MenuRow.qml
        qml/controls/Note.qml
        qml/controls/Panel.qml
        qml/controls/ScrollMark.qml
        qml/controls/SearchField.qml
        qml/controls/Section.qml
        qml/controls/SectionList.qml
        qml/controls/Spinner.qml
        qml/controls/TextBox.qml
        qml/controls/Tip.qml
        qml/screens/About.qml
        qml/screens/AboutBlocks.qml
        qml/screens/AccountMenu.qml
        qml/screens/WorkspacesBox.qml
        qml/screens/SourcesBox.qml
        qml/screens/ArrangeBar.qml
        qml/screens/BulkBar.qml
        qml/screens/BulkProgress.qml
        qml/screens/CardScreen.qml
        qml/screens/Connect.qml
        qml/screens/DisplayBar.qml
        qml/screens/DiscoverKvms.qml
        qml/screens/EditKvm.qml
        qml/screens/Enlarged.qml
        qml/screens/ConsoleDetails.qml
        qml/screens/HistoryGraph.qml
        qml/screens/FloatingKeyboard.qml
        qml/screens/ExportBox.qml
        qml/screens/AddKvm.qml
        qml/screens/ImportBox.qml
        qml/screens/FirmwareBox.qml
        qml/screens/MachineMenu.qml
        qml/screens/MediaBox.qml
        qml/screens/NoticeList.qml
        qml/screens/OpenInBox.qml
        qml/screens/OwnExportBox.qml
        qml/screens/OwnImportBox.qml
        qml/screens/Question.qml
        qml/screens/SendKeys.qml
        qml/screens/ServerPanel.qml
        qml/screens/SettingsAbout.qml
        qml/screens/SettingsAlerts.qml
        qml/screens/AppLockBox.qml
        qml/screens/SettingsSecurity.qml
        qml/screens/SettingsServerFiles.qml
        qml/screens/SettingsActions.qml
        qml/screens/SettingsBox.qml
        qml/screens/SettingsFiles.qml
        qml/screens/SettingsGeneral.qml
        qml/screens/SettingsVideo.qml
        qml/screens/SettingsUpdates.qml
        qml/screens/SettingsKvms.qml
        qml/screens/Tile.qml
        qml/screens/TopBar.qml
        qml/screens/TwoFactor.qml
        qml/screens/TypeCode.qml
        qml/screens/TypeText.qml
        qml/screens/ViewMenu.qml
        qml/screens/Wall.qml
)
qt_add_resources(qkvm_ui qkvm_brand
    PREFIX "/qkvm"
    FILES brand/mark.svg
)
qkvm_spare_generated_qml(qkvm_ui)
target_include_directories(qkvm_ui PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_include_directories(qkvm_ui PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_compile_definitions(qkvm_ui PRIVATE QKVM_DESKTOP_VERSION="${PROJECT_VERSION}")
target_link_libraries(qkvm_ui
    PUBLIC Qt6::Core Qt6::Gui Qt6::Qml Qt6::Quick qkvm_base qkvm_core qkvm_engine qkvm_input
    # (powrprof: Windows' own, for asking whether the display is being kept awake. wtsapi32:
    # Windows' own, for being told that the session was locked while a machine is controlled. shell32 and ole32:
    # Windows' own, for showing a verified update in its folder. qkvm_still_shape: what a KVM's snapshot or an alert's
    # picture is held to before Qt's decoders see a byte of it, base/still_shape.h.)
    PRIVATE qkvm_build qkvm_still_shape Qt6::Svg powrprof wtsapi32 shell32 ole32
)

# A wall of made-up machines, for the tests of the screens and for the rig. The program never links it.
qt_add_library(qkvm_ui_pretend STATIC
    pretend/pretend_start.h pretend/pretend_tray.h pretend/pretend_wall.h pretend/pretend_wall.cpp)
target_include_directories(qkvm_ui_pretend PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/pretend")
target_link_libraries(qkvm_ui_pretend PUBLIC qkvm_ui PRIVATE qkvm_build)

configure_file(win/brand.rc.in "${CMAKE_CURRENT_BINARY_DIR}/brand.rc" @ONLY)
qt_add_executable(qkvm-desktop WIN32 main.cpp "${CMAKE_CURRENT_BINARY_DIR}/brand.rc")
target_link_libraries(qkvm-desktop PRIVATE qkvm_build qkvm_ui qkvm_uiplugin)

# qKVM Setup's update check (win/update_check.cpp): Windows' own calls and a static C runtime alone, so that it runs
# where nothing else of qKVM is. The setup carries it (tools/build_setup.ps1 -UpdateCheck) and puts it at the program's
# own name while the earlier version is set aside for a copy; it is never in the package, nor installed under its own
# name. With the program's icon and version, as it stands in the program's place.
add_executable(qkvm-update-check WIN32 win/update_check.cpp "${CMAKE_CURRENT_BINARY_DIR}/brand.rc")
set_target_properties(qkvm-update-check PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
target_link_libraries(qkvm-update-check PRIVATE qkvm_build user32)

# Uses only the Windows SDK and a static C runtime, so it can run outside the package
# while Windows replaces the application. No Qt DLL stays open through deployment.
set(QKVM_PACKAGE_NAME "qKVM.Desktop" CACHE STRING "Stable Windows package identity")
set(QKVM_PACKAGE_PUBLISHER "" CACHE STRING "Public subject name of the Windows signing certificate")
if(NOT QKVM_PACKAGE_NAME MATCHES "^[A-Za-z0-9.-]+$" OR
   QKVM_PACKAGE_PUBLISHER MATCHES "[\"\\\r\n]")
    message(FATAL_ERROR "Use a valid package identity and a publisher with no quotes, backslashes or newlines.")
endif()
configure_file(installer/config.h.in installer_config.h @ONLY)
add_executable(qkvm-setup WIN32 installer/main.cpp installer/transaction.cpp
    installer/health_exchange.cpp installer/setup_launch.cpp installer/native_health.cpp installer/setup_context.cpp
    win/cache_paths.cpp)
set_target_properties(qkvm-setup PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
target_include_directories(qkvm-setup PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(qkvm-setup PRIVATE qkvm_build qkvm_base windowsapp shell32 shlwapi wintrust crypt32 ole32 advapi32)
qkvm_add_test(test_ui_install_transaction SOURCES tests/test_install_transaction.cpp installer/transaction.cpp
    LIBRARIES qkvm_ui)
add_executable(test_installer_storage WIN32 installer/main.cpp installer/transaction.cpp
    installer/health_exchange.cpp installer/setup_launch.cpp installer/native_health.cpp installer/setup_context.cpp
    win/cache_paths.cpp)
target_compile_definitions(test_installer_storage PRIVATE QKVM_INSTALLER_TEST)
target_include_directories(test_installer_storage PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
set_target_properties(test_installer_storage PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
# (It carries the C library in it, as the installer does: the quiet library built so.)
target_link_libraries(test_installer_storage PRIVATE qkvm_build qkvm_base qkvm_test_quiet_static windowsapp shell32 shlwapi wintrust crypt32
    ole32 advapi32)
add_test(NAME test_installer_storage COMMAND test_installer_storage "${CMAKE_BINARY_DIR}/installer-storage-tests")
qkvm_test_runs(test_installer_storage test_installer_storage)
set_tests_properties(test_installer_storage PROPERTIES TIMEOUT 30)

qkvm_add_test(test_ui_discovery_view SOURCES tests/test_discovery_view.cpp
    LIBRARIES qkvm_ui qkvm_uiplugin)
qkvm_add_test(test_ui_about_model SOURCES tests/test_about_model.cpp LIBRARIES qkvm_ui)
qkvm_add_test(test_ui_cache_paths SOURCES tests/test_cache_paths.cpp LIBRARIES qkvm_ui)
# The program's end by force (ui::LastEnd) beside a file that is still being written: this program, started by itself,
# ends as main() does.
qkvm_add_test(test_ui_last_end SOURCES tests/test_last_end.cpp LIBRARIES qkvm_ui)
target_include_directories(test_ui_last_end PRIVATE ../core/tests)
add_executable(qkvm-crash-test-child tests/crash_child.cpp win/crash_report.cpp win/cache_paths.cpp win/last_end.cpp)
target_include_directories(qkvm-crash-test-child PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_compile_definitions(qkvm-crash-test-child PRIVATE QKVM_DESKTOP_VERSION="${PROJECT_VERSION}")
target_link_libraries(qkvm-crash-test-child PRIVATE qkvm_build qkvm_base windowsapp shell32 ole32)
qkvm_add_test(test_ui_crash_report SOURCES tests/test_crash_report.cpp LIBRARIES qkvm_ui TIMEOUT 90)
add_dependencies(test_ui_crash_report qkvm-crash-test-child)
qkvm_add_test(test_ui_app_lock SOURCES tests/test_app_lock.cpp LIBRARIES qkvm_ui qkvm_core_stand_in)
# (And a VNC server by hand, for a typing that stops at Lock: 6.18.)
target_include_directories(test_ui_app_lock PRIVATE ../rfb/tests)
target_compile_definitions(test_ui_app_lock PRIVATE QKVM_TESTDATA="${CMAKE_SOURCE_DIR}/.testdata")
qkvm_add_test(test_ui_bulk_run SOURCES tests/test_bulk_run.cpp LIBRARIES qkvm_ui)
# (And a JetKVM by hand on this PC's own address, for its pointer in the fitted view.)
qkvm_add_test(test_ui_control SOURCES tests/test_control.cpp
    LIBRARIES qkvm_ui qkvm_core_stand_in qkvm_webrtc qkvm_clips TIMEOUT 300)
target_compile_definitions(test_ui_control PRIVATE QKVM_TESTDATA="${CMAKE_SOURCE_DIR}/.testdata")
# (More tests than the sections an object file holds by default in Debug, C1128: the review of the eighth re-check's
# fixes added one.)
target_compile_options(test_ui_control PRIVATE /bigobj)
# How large a machine's picture is in its enlarged view, and where the pointer is in it, in numbers (b10).
qkvm_add_test(test_ui_picture_scale SOURCES tests/test_picture_scale.cpp LIBRARIES qkvm_ui)
# And a machine shown large at a scale as a person sees it and points at it: laid out by the pictures that come, its
# whole screen within the pointer's reach wherever it is scrolled (a screens program of its own, of a few rows). And the
# wall's cards at every width and at Windows' scales, in another: the two were one, whose 247 to 261 s in Debug with
# five programs at once on a builder VM were up to 87% of its 300. And the page before there is a wall, its card and the
# buttons at the foot of the window, at Windows' scales.
foreach(screens IN ITEMS scaled scaled_card start_page)
    qkvm_add_test(test_ui_${screens}_screens SOURCES tests/test_${screens}_screens.cpp tests/screens_test.h
        LIBRARIES qkvm_ui qkvm_uiplugin qkvm_ui_pretend qkvm_core_stand_in TIMEOUT 300)
endforeach()
# Explicit integration runner: only tools/test_web_compat.py supplies a disposable server.
qt_add_executable(qkvm-web-compat-tests tests/test_web_compat.cpp)
target_link_libraries(qkvm-web-compat-tests PRIVATE qkvm_ui qkvm_test_quiet Qt6::Test)
# (Its words case holds the server's served words.json to the copy beside the program, as test_ui_words holds Words.qml.)
target_compile_definitions(qkvm-web-compat-tests PRIVATE QKVM_WORDS_JSON="${CMAKE_CURRENT_SOURCE_DIR}/words.json")
qkvm_add_test(test_ui_console_tools SOURCES tests/test_console_tools.cpp tests/place_that_does_not_answer.h
    LIBRARIES qkvm_ui)
qkvm_add_test(test_ui_keyboard_hook SOURCES tests/test_keyboard_hook.cpp LIBRARIES qkvm_ui)
# (It reads the program's own sources, to see that nothing in them types into Windows.)
target_compile_definitions(test_ui_keyboard_hook PRIVATE QKVM_SOURCES="${CMAKE_SOURCE_DIR}")
qkvm_add_test(test_ui_files_view SOURCES tests/test_files_view.cpp tests/place_that_does_not_answer.h
    LIBRARIES qkvm_ui)
# The two boxes for this PC's own wall as a file. What they ask and are shown, over the program's own
# reader and writer and a wall that fails its test rather than have anything asked at an address that
# is not this PC's own (core/tests/wall_of_a_test.h); and the screens themselves, by the buttons a
# person presses. (A good many of these wait out the moment a list is looked at before it is taken from.)
qkvm_add_test(test_ui_own_files_view SOURCES tests/test_own_files_view.cpp tests/wall_files_by_hand.h
    tests/place_that_does_not_answer.h
    LIBRARIES qkvm_ui qkvm_core_stand_in TIMEOUT 300)
target_compile_definitions(test_ui_own_files_view PRIVATE
    QKVM_EXPORT_EXAMPLES="${CMAKE_SOURCE_DIR}/core/tests/data/export"
    QKVM_TESTDATA="${CMAKE_SOURCE_DIR}/.testdata")
# The screens of the two boxes, in four programs (one took 598 of its 600 s in Debug on the slow cores, and 492 in
# gate 47; PERF, 2026-11-15): the boxes in use, the boxes holding still, their room at every size, and every state of
# them in both looks. What they share is in tests/own_files_screens_test.h. Their limits: see below.
foreach(part IN ITEMS use hold room looks)
    qkvm_add_test(test_ui_own_files_screens_${part} SOURCES tests/test_own_files_screens_${part}.cpp
        tests/own_files_screens_test.h tests/wall_files_by_hand.h
        LIBRARIES qkvm_ui qkvm_uiplugin qkvm_ui_pretend qkvm_core_stand_in TIMEOUT 600)
    target_compile_definitions(test_ui_own_files_screens_${part} PRIVATE
        QKVM_EXPORT_EXAMPLES="${CMAKE_SOURCE_DIR}/core/tests/data/export"
        QKVM_TESTDATA="${CMAKE_SOURCE_DIR}/.testdata")
endforeach()
# Measured limits, each about 57% above the worst of two Debug runs on the slow cores beside other builders (the one
# program's run, by the cases of each, and the four side by side with the wall's and the console's screens): in use
# 192.2 and 177.5 s: 300; holding still 178.0 and 173.5 s: 280; their room 170.2 and 171.8 s: 270; every state in both
# looks 177.6 and 199.5 s: 320. The address sanitizer's have Debug's until a gate has measured them; Release: 600, as
# the one program had. (tools/test_review_guards.ps1 holds each preset to these.)
set_tests_properties(test_ui_own_files_screens_use PROPERTIES
    TIMEOUT "$<IF:$<CONFIG:Debug>,300,$<IF:$<CONFIG:RelWithDebInfo>,300,600>>")
set_tests_properties(test_ui_own_files_screens_hold PROPERTIES
    TIMEOUT "$<IF:$<CONFIG:Debug>,280,$<IF:$<CONFIG:RelWithDebInfo>,280,600>>")
set_tests_properties(test_ui_own_files_screens_room PROPERTIES
    TIMEOUT "$<IF:$<CONFIG:Debug>,270,$<IF:$<CONFIG:RelWithDebInfo>,270,600>>")
set_tests_properties(test_ui_own_files_screens_looks PROPERTIES
    TIMEOUT "$<IF:$<CONFIG:Debug>,320,$<IF:$<CONFIG:RelWithDebInfo>,320,600>>")
qkvm_add_test(test_ui_live_picture SOURCES tests/test_live_picture.cpp LIBRARIES qkvm_ui qkvm_core_stand_in)
qkvm_add_test(test_ui_look SOURCES tests/test_look.cpp LIBRARIES qkvm_ui)
qkvm_add_test(test_ui_video_host SOURCES tests/test_video_host.cpp LIBRARIES qkvm_ui)
target_compile_definitions(test_ui_video_host PRIVATE QKVM_TESTDATA="${CMAKE_SOURCE_DIR}/.testdata")
target_include_directories(test_ui_video_host PRIVATE "${CMAKE_SOURCE_DIR}/engine/tests")
# Its limit is measured, as the gate's time margins ask (it took 104.1 s of the two minutes, 87%, under the address
# sanitizer in gate int1202p): under the address sanitizer too, the slowest of its presets, on a builder VM of 24 cores at
# 155 cases: 98.2 s alone, 91.5 to 133.4 s four at once, 96.5 to 97.8 s eight at once beside 24 busy processes, and 119.7
# to 124.8 s sixteen at once beside 48 (Debug, beside other builders' jobs: 88 s). 240, about 80% above the worst.
qkvm_add_test(test_ui_machine_actions SOURCES tests/test_machine_actions.cpp LIBRARIES qkvm_ui qkvm_core_stand_in
    TIMEOUT 240)
# (More tests than the sections an object file holds by default in Debug, C1128: the sixth re-check of the outside
# review of 0.2.1 added some.)
target_compile_options(test_ui_machine_actions PRIVATE /bigobj)
qkvm_add_test(test_ui_machine_menu SOURCES tests/test_machine_menu.cpp LIBRARIES qkvm_ui)
# The menu of this PC's own wall where no server says what a machine can be asked (P5: Fingerbot, BIOS setup).
qkvm_add_test(test_ui_own_machine_menu SOURCES tests/test_own_machine_menu.cpp LIBRARIES qkvm_ui)
qkvm_add_test(test_ui_mark SOURCES tests/test_mark.cpp LIBRARIES qkvm_ui)
# (Against two stand-in servers and a made-up KVM at once.)
qkvm_add_test(test_ui_merged_wall SOURCES tests/test_merged_wall.cpp LIBRARIES qkvm_ui qkvm_core_stand_in)
target_compile_definitions(test_ui_merged_wall PRIVATE QKVM_TESTDATA="${CMAKE_SOURCE_DIR}/.testdata")
# The boxes that add and change a KVM, each against made-up KVMs that are asked and signed in to,
# and each yes waited for as a person waits: two minutes where the PC is quick. Measured under the address
# sanitizer: 172.9 to 181.2 s in gates 24 to 27 passing, and 258.03 s of 300 (86%) in gate 27's first run, which
# had one case fail and wait out its checks: 420, about 63% above that.
qkvm_add_test(test_ui_own_wall SOURCES tests/test_own_wall.cpp LIBRARIES qkvm_ui qkvm_core_stand_in TIMEOUT 420)
target_compile_definitions(test_ui_own_wall PRIVATE QKVM_TESTDATA="${CMAKE_SOURCE_DIR}/.testdata")
# The box that adds Proxmox VE guests (wave 2): a token's guests listed to tick, the ticked ones added.
qkvm_add_test(test_ui_own_wall_proxmox SOURCES tests/test_own_wall_proxmox.cpp LIBRARIES qkvm_ui qkvm_core_stand_in)
target_compile_definitions(test_ui_own_wall_proxmox PRIVATE QKVM_TESTDATA="${CMAKE_SOURCE_DIR}/.testdata")
qkvm_add_test(test_ui_notices SOURCES tests/test_notices.cpp LIBRARIES qkvm_ui)
qkvm_add_test(test_ui_pc_source SOURCES tests/test_pc_source.cpp LIBRARIES qkvm_ui qkvm_core_stand_in)
qkvm_add_test(test_ui_server_source SOURCES tests/test_server_source.cpp LIBRARIES qkvm_ui qkvm_core_stand_in)
# A sign-in in the browser (0.5.0) from the press to the wall, against a stand-in that answers as 0.5.0 does; no browser is
# ever opened.
qkvm_add_test(test_ui_browser_sign_in SOURCES tests/test_browser_sign_in.cpp LIBRARIES qkvm_ui qkvm_core_stand_in)
target_compile_definitions(test_ui_browser_sign_in PRIVATE QKVM_TESTDATA="${CMAKE_SOURCE_DIR}/.testdata")
qkvm_add_test(test_ui_single_instance SOURCES tests/test_single_instance.cpp LIBRARIES qkvm_ui)
# What a start finds of an update that did not finish, in a folder of the test's own (the setup's staged install).
qkvm_add_test(test_ui_unfinished_update SOURCES tests/test_unfinished_update.cpp LIBRARIES qkvm_ui)
qkvm_add_test(test_ui_update_check SOURCES tests/test_update_check.cpp LIBRARIES qkvm_ui)
add_dependencies(test_ui_update_check qkvm-update-check)
# Setup's request to end an installed copy, under names of the test's own.
qkvm_add_test(test_ui_quit_requests SOURCES tests/test_quit_requests.cpp LIBRARIES qkvm_ui)
qkvm_add_test(test_ui_tray_keeper SOURCES tests/test_tray_keeper.cpp LIBRARIES qkvm_ui qkvm_ui_pretend)
qkvm_add_test(test_ui_wall SOURCES tests/test_wall.cpp LIBRARIES qkvm_ui qkvm_ui_pretend)
qkvm_add_test(test_ui_wall_news SOURCES tests/test_wall_news.cpp LIBRARIES qkvm_ui)
qkvm_add_test(test_ui_wall_teller SOURCES tests/test_wall_teller.cpp LIBRARIES qkvm_ui qkvm_ui_pretend)
qkvm_add_test(test_ui_wall_cards SOURCES tests/test_wall_cards.cpp LIBRARIES qkvm_ui)
# The words the server and this program share: Words.qml and the cards against the copy of the server's words.json
# kept beside them (ui/words-from.txt says from where). A word the server has and this program lacks fails here.
qkvm_add_test(test_ui_words SOURCES tests/test_words.cpp LIBRARIES qkvm_ui qkvm_uiplugin)
target_compile_definitions(test_ui_words PRIVATE QKVM_WORDS_JSON="${CMAKE_CURRENT_SOURCE_DIR}/words.json")
qkvm_add_test(test_ui_wall_key SOURCES tests/test_wall_key.cpp LIBRARIES qkvm_ui)
qkvm_add_test(test_ui_wall_windows SOURCES tests/test_wall_windows.cpp tests/place_that_does_not_answer.h
    LIBRARIES qkvm_ui qkvm_ui_pretend qkvm_core_stand_in)
target_compile_definitions(test_ui_wall_windows PRIVATE QKVM_TESTDATA="${CMAKE_SOURCE_DIR}/.testdata")
target_include_directories(test_ui_wall_windows PRIVATE "${CMAKE_SOURCE_DIR}/engine/tests")
qkvm_add_test(test_ui_window_keeper SOURCES tests/test_window_keeper.cpp LIBRARIES qkvm_ui)
qkvm_add_test(test_ui_settings_view SOURCES tests/test_settings_view.cpp LIBRARIES qkvm_ui qkvm_ui_pretend)
qkvm_add_test(test_ui_updates_view SOURCES tests/test_updates_view.cpp LIBRARIES qkvm_ui qkvm_core_stand_in bcrypt)
# (And a VNC server by hand, for a session that is ended with the program.)
target_include_directories(test_ui_updates_view PRIVATE ../core/tests ../rfb/tests)
# A program that has handed over to Setup and whose quit is stuck: only ui::HandOverEnd ends it.
# (And one whose very last, after all of its own, is: only ui::LastEnd does.)
add_executable(qkvm-test-stuck-program WIN32 tests/stuck_program.cpp win/hand_over_end.cpp win/last_end.cpp)
target_link_libraries(qkvm-test-stuck-program PRIVATE qkvm_build qkvm_base qkvm_test_quiet shell32)
set_target_properties(qkvm-test-stuck-program PROPERTIES AUTOMOC OFF AUTOUIC OFF AUTORCC OFF)
# Where a program started with an environment keeps its data: the program itself is started by a test only with a
# scratch home, and only where this says so.
add_executable(qkvm-test-where-data WIN32 tests/where_data.cpp)
target_link_libraries(qkvm-test-where-data PRIVATE qkvm_build qkvm_test_quiet shell32 ole32)
set_target_properties(qkvm-test-where-data PROPERTIES AUTOMOC OFF AUTOUIC OFF AUTORCC OFF)
# (And the program itself, started while Setup works, which must end at once.)
add_dependencies(test_ui_updates_view qkvm-test-stand-in-setup qkvm-test-stuck-program qkvm-test-where-data qkvm-desktop)
# The KVMs of this PC's wall as the settings box lists them, over a wall whose KVMs are at ports of this
# PC's own address where nothing answers.
qkvm_add_test(test_ui_own_kvms_view SOURCES tests/test_own_kvms_view.cpp LIBRARIES qkvm_ui qkvm_core_stand_in bcrypt)
# And the settings box itself, in its sections, by the buttons and keys a person presses, over the same
# kind of wall. (Measured whole on the slow cores of a loaded PC, 2026-11-16, with the VNC servers by hand, 84
# cases: 394.05 and 441.11 s in the debug preset, and 315.16 s under the address sanitizer, the asan preset's
# one run. The larger, Debug's, is under half of 900: 900 in every preset. 600 was 72% of Debug's then. Since then
# Debug took 792 s on a PC with Windows on Arm, and the start page's cases came to it, 28 to 42 s in Debug on a
# builder VM: 1200, in every preset.)
qkvm_add_test(test_ui_settings_screens SOURCES tests/test_settings_screens.cpp
    LIBRARIES qkvm_ui qkvm_uiplugin qkvm_ui_pretend qkvm_core_stand_in bcrypt TIMEOUT 1200)
# (And VNC servers by hand, over TLS with the tests' own certificates.)
target_include_directories(test_ui_settings_screens PRIVATE ../core/tests ../rfb/tests)
target_compile_definitions(test_ui_settings_screens PRIVATE QKVM_TESTDATA="${CMAKE_SOURCE_DIR}/.testdata")
# The screens of a PC with Intel AMT in every state, in the program's own window over this PC's wall, against stand-in
# engines at loopback addresses of their own on the engine's ports (16993, 16992); each in both looks, its pictures
# kept where QKVM_SCREENSHOTS says, or beside the results' file. Its limit is measured on a builder VM: 81 and 88 s in
# Debug, 79 s under the address sanitizer (2026-12-11); 240, nearly three times the worst, as the screens programs have
# taken up to two and a half times their quiet time on cores busy with other builders.
qkvm_add_test(test_ui_amt_screens SOURCES tests/test_amt_screens.cpp tests/screens_test.h
    LIBRARIES qkvm_ui qkvm_uiplugin qkvm_ui_pretend qkvm_core_stand_in TIMEOUT 240)
target_include_directories(test_ui_amt_screens PRIVATE ../core/tests ../rfb/tests)
target_compile_definitions(test_ui_amt_screens PRIVATE
    QKVM_EXPORT_EXAMPLES="${CMAKE_SOURCE_DIR}/core/tests/data/export"
    QKVM_TESTDATA="${CMAKE_SOURCE_DIR}/.testdata")
# (It speaks to stand-in servers through whole sessions, eighty times over: four minutes now, 238.52 to
# 243.93 s in all three presets of 2026-10-26, which was 80% of the 300 it had: 420.)
qkvm_add_test(test_ui_server_session SOURCES tests/test_server_session.cpp
    LIBRARIES qkvm_ui qkvm_core_stand_in bcrypt TIMEOUT 500)
target_compile_definitions(test_ui_server_session PRIVATE QKVM_TESTDATA="${CMAKE_SOURCE_DIR}/.testdata")
# (Five thousand lines and the made-up kvmd beside them, whose drive's read-backs a later case set: more sections than
# an object file holds by default in Debug, C1128.)
target_compile_options(test_ui_server_session PRIVATE /bigobj)
# The screens, in five programs by area (one was the slowest program by far, and grew with every step):
# the wall and its cards, the bar's room at every width, a machine shown large, the boxes that add and change a KVM of
# this PC's own wall, and the other boxes. Each opens its windows one after another; what they share is in
# tests/screens_test.h. (The larger files hold more tests than the compiler's usual kind of object file has room for.)
foreach(screens IN ITEMS wall bar console box kvm_box)
    qkvm_add_test(test_ui_${screens}_screens SOURCES tests/test_${screens}_screens.cpp tests/screens_test.h
        LIBRARIES qkvm_ui qkvm_uiplugin qkvm_ui_pretend qkvm_core_stand_in TIMEOUT 600)
    target_compile_options(test_ui_${screens}_screens PRIVATE /bigobj)
endforeach()
# Measured limits, each about 57% above the worst of the Debug runs on the slow cores of a PC busy with
# other builders: the console's 427.22, 644.42, 468.49 and 499.21 s: 1020; the boxes' 406.99, 438.41, 422.67
# and 363.13 s: 700 (2026-10-29). The wall's program took 1000.89 and 1080.45 s on 2026-10-30, with six
# builders on those cores, over the 1000 it had, and was split by area: the wall's part 429.36 and 531.85 s:
# 840; the bar's room at every width, the most of it one test of 99 rows of widths and walls, 664.89 and
# 530.33 s: 1050. The boxes' had grown to 601.53 s by 2026-12-22, and those that add and change a KVM became a program
# of their own: 302.10 and 337.64 s in Debug on a quiet builder VM, under half of the 700 that both have.
# The address sanitizer's are not measured yet: the one program they were took about as long
# there as in Debug (684.85 and 693.09 s, gate 21), so each has its Debug limit there until a gate has
# measured it. Release: 600, as the one program had (198.45 s for all). (The console's anew by the gates of 0.5.0 on
# the VM, 679.74 s in Debug: 1100. The boxes' took 593.42 s there, still in one program: it had 950.)
# (tools/test_review_guards.ps1 holds each preset to these, as CTest applies them.)
set_tests_properties(test_ui_wall_screens PROPERTIES
    TIMEOUT "$<IF:$<CONFIG:Debug>,840,$<IF:$<CONFIG:RelWithDebInfo>,840,600>>")
set_tests_properties(test_ui_bar_screens PROPERTIES
    TIMEOUT "$<IF:$<CONFIG:Debug>,1050,$<IF:$<CONFIG:RelWithDebInfo>,1050,600>>")
set_tests_properties(test_ui_console_screens PROPERTIES
    TIMEOUT "$<IF:$<CONFIG:Debug>,1100,$<IF:$<CONFIG:RelWithDebInfo>,1100,600>>")
set_tests_properties(test_ui_box_screens PROPERTIES
    TIMEOUT "$<IF:$<CONFIG:Debug>,700,$<IF:$<CONFIG:RelWithDebInfo>,700,600>>")
set_tests_properties(test_ui_kvm_box_screens PROPERTIES
    TIMEOUT "$<IF:$<CONFIG:Debug>,700,$<IF:$<CONFIG:RelWithDebInfo>,700,600>>")

qkvm_add_test(test_ui_alerts_view SOURCES tests/test_alerts_view.cpp LIBRARIES qkvm_ui qkvm_core_stand_in)
# This PC's own screen watches in the alerts, in Details and in the Change box (c7).
qkvm_add_test(test_ui_own_screen_alerts SOURCES tests/test_own_screen_alerts.cpp LIBRARIES qkvm_ui qkvm_core_stand_in)
qkvm_add_test(test_ui_quick_access SOURCES tests/test_quick_access.cpp
    LIBRARIES qkvm_ui qkvm_core_stand_in qkvm_ui_pretend)

# A whole profile as a person makes one, by this build's own code, with its secrets in memory and its one server a
# stand-in on this PC's own address: what made the upgrade fixtures of each published version, built at that version
# (tests/fixtures/profiles/README.md). For tests only; never in a package.
qt_add_executable(qkvm-test-make-profile tests/profile_maker.cpp)
target_link_libraries(qkvm-test-make-profile PRIVATE qkvm_build qkvm_test_quiet qkvm_ui qkvm_core_stand_in Qt6::Test)
target_compile_definitions(qkvm-test-make-profile PRIVATE QKVM_DESKTOP_VERSION="${PROJECT_VERSION}"
    QKVM_EXPORT_EXAMPLES="${CMAKE_SOURCE_DIR}/core/tests/data/export")
# What a version's own Windows code makes of each secret of a fixture (review 012, M3): its windows_secrets.cpp
# compiled against a Credential Manager in memory; built at each fixture's commit as the maker is. For tests only.
qt_add_executable(qkvm-test-credential-shape tests/credential_shape.cpp tests/credential_capture.h
    tests/windows_secrets_in_memory.h)
target_link_libraries(qkvm-test-credential-shape PRIVATE qkvm_build qkvm_test_quiet qkvm_core)
# The VM step's writer: a fixture into the Credential Manager and profile folder of a throwaway VM's user, by the
# fixture's own version's Windows code (built at its commit). It refuses on any machine not made for it. For tests only.
qt_add_executable(qkvm-test-write-profile tests/profile_writer.cpp tests/profile_writing.h tests/disposable_machine.h)
target_link_libraries(qkvm-test-write-profile PRIVATE qkvm_build qkvm_test_quiet qkvm_core shell32 ole32)
# What this build's Windows code finds of the records each published version's own wrote (credentials.json of each
# fixture): their names, their type, their bytes; and that it writes them in the same shape.
qkvm_add_test(test_ui_credential_shapes SOURCES tests/test_credential_shapes.cpp tests/credential_capture.h
    tests/windows_secrets_in_memory.h LIBRARIES qkvm_core)
target_compile_definitions(test_ui_credential_shapes PRIVATE
    QKVM_PROFILE_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/profiles")
# Everything each published version kept, read by this build as the person left it (SPEC.md section 11): its own
# profile, made by that version's code, from a scratch folder and a store in memory; and its one server a stand-in at
# the port the fixture names, on this PC's own address. Each version's app password is derived once (scrypt).
qkvm_add_test(test_ui_upgrade_continuity SOURCES tests/test_upgrade_continuity.cpp
    LIBRARIES qkvm_ui qkvm_core_stand_in TIMEOUT 300)
target_compile_definitions(test_ui_upgrade_continuity PRIVATE
    QKVM_PROFILE_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/profiles")
# The VM step "upgrade keeps everything" (tools/test_upgrade_keeps_vm.ps1), its check: what an upgrade made of a
# published version's profile (put in place by that version's writer above) read back as this build reads it, and
# compared with the fixture. For a throwaway virtual machine only (it refuses anywhere else); a test program, never in
# a package.
qt_add_executable(qkvm-test-check-profile tests/profile_checker.cpp tests/profile_loading.h tests/profile_writing.h
    tests/disposable_machine.h)
target_link_libraries(qkvm-test-check-profile PRIVATE qkvm_build qkvm_test_quiet qkvm_core shell32 ole32)
target_compile_definitions(qkvm-test-check-profile PRIVATE QKVM_DESKTOP_VERSION="${PROJECT_VERSION}")
# Its own test: into a store in memory and a scratch folder; the program itself is started only to be seen to refuse.
qkvm_add_test(test_ui_profile_loading SOURCES tests/test_profile_loading.cpp tests/profile_loading.h tests/profile_writing.h
    tests/disposable_machine.h LIBRARIES qkvm_core qkvm_core_stand_in shell32 ole32)
target_compile_definitions(test_ui_profile_loading PRIVATE
    QKVM_PROFILE_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/profiles")
add_dependencies(test_ui_profile_loading qkvm-test-check-profile qkvm-test-write-profile)
qkvm_add_test(test_ui_shared_live SOURCES tests/test_shared_live.cpp LIBRARIES qkvm_ui qkvm_core_stand_in)
qkvm_add_test(test_ui_fixture_phase SOURCES tests/test_fixture_phase.cpp tests/fixture_phase.h LIBRARIES Qt6::Core)
qkvm_add_test(test_ui_details_view SOURCES tests/test_details_view.cpp LIBRARIES qkvm_ui qkvm_core_stand_in)
# The picture that set off a screen alert: scaled once beside the interface, to the size it is shown at, and painted
# as it is.
qkvm_add_test(test_ui_alert_picture SOURCES tests/test_alert_picture.cpp LIBRARIES qkvm_ui)
# The box for a machine's virtual media through its qKVM: its looks, questions and answers, an upload among them,
# each against a stand-in server; one waits out a look asked again five seconds later.
qkvm_add_test(test_ui_media_view SOURCES tests/test_media_view.cpp LIBRARIES qkvm_ui qkvm_core_stand_in)
# And that box for a JetKVM of this PC's own wall (A3): its drives, its words, a mount as a disk and an upload, against
# the JetKVM by hand and its storage.
qkvm_add_test(test_ui_jetkvm_media_box SOURCES tests/test_jetkvm_media_box.cpp
    LIBRARIES qkvm_ui qkvm_core_stand_in qkvm_webrtc qkvm_clips TIMEOUT 300)
target_compile_definitions(test_ui_jetkvm_media_box PRIVATE QKVM_TESTDATA="${CMAKE_SOURCE_DIR}/.testdata")

qkvm_add_test(test_ui_startup_check SOURCES tests/test_startup_check.cpp
    installer/health_exchange.cpp installer/package_environment.cpp installer/setup_launch.cpp LIBRARIES ole32)
add_dependencies(test_ui_startup_check qkvm-setup)

qkvm_add_test(test_ui_installer_backend SOURCES tests/test_installer_backend.cpp
    installer/native_health.cpp installer/health_exchange.cpp installer/transaction.cpp installer/setup_context.cpp installer/setup_launch.cpp
    LIBRARIES qkvm_base ole32 windowsapp shell32 advapi32)