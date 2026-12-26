add_executable(tether_test
    test_base64.cpp
    test_camera_frame.cpp
    test_clipboard.cpp
    test_airpods.cpp
    test_audio.cpp
    test_bluetooth_objects.cpp
    test_bluetooth_monitor.cpp
    test_bluetooth_kernel_links.cpp
    test_bluetooth_pairing.cpp
    test_bluetooth_supervisor.cpp
    test_bmessage.cpp
    test_bmessage_build.cpp
    test_ancs_parser.cpp
    test_ancs_sequencer.cpp
    test_ancs_notifications.cpp
    test_groups.cpp
    test_bt_diagnostics.cpp
    test_telephony.cpp
    test_hands_free.cpp
    test_notification_history.cpp
    test_notification_inbox.cpp
    test_vcard.cpp
    test_journal.cpp
    test_removed_threads.cpp
    test_catch_up.cpp
    test_message_fallback.cpp
    test_map_session.cpp
    test_crypto.cpp
    test_secret_store.cpp
    secret_test_env.cpp
    test_discovery.cpp
    test_lan_info.cpp
    test_net_trust.cpp
    test_outbox.cpp
    test_event_loop.cpp
    test_display_width.cpp
    test_extension_host.cpp
    test_file_transfer.cpp
    test_log.cpp
    test_net.cpp
    test_otp.cpp
    test_otp_classifier.cpp
    test_app_icons.cpp
    test_paths.cpp
    test_session_bus_watcher.cpp
    test_obex_profile_ops.cpp
    test_message_format.cpp
    test_tui_util.cpp
    test_service.cpp
    test_gtk_autostart.cpp
    test_verbs.cpp
    test_cli_options.cpp
    ../src/gtk/autostart.cpp
    ../src/ui_common/message_format.cpp
    ../src/ui_common/notification_inbox.cpp
    ../src/ui_common/ui_text.cpp
    ../src/tui/util.cpp
    ../src/cli/bt_commands.cpp
    ../src/cli/daemon_io.cpp
    ../src/cli/install_commands.cpp
    ../src/cli/native_host.cpp
    ../src/cli/network_commands.cpp
    ../src/cli/options.cpp
    ../src/cli/output.cpp
    ../src/cli/share_commands.cpp
    ../src/cli/verbs.cpp
)

target_include_directories(tether_test PRIVATE
    ../src/core/include
)

target_link_libraries(tether_test PRIVATE
    tether
    GTest::gtest_main
)
target_compile_definitions(tether_test PRIVATE
    TETHER_NOTIFICATION_ICONS_DIR="${CMAKE_SOURCE_DIR}/src/gtk/icons/notifications"
)

include(GoogleTest)
gtest_discover_tests(tether_test)

# The daemon's popups against a stand-in notification server. Its own process, because libnotify and GIO
# read the bus address and data directories once.
pkg_check_modules(LIBNOTIFY REQUIRED IMPORTED_TARGET libnotify)
pkg_check_modules(GIO_UNIX REQUIRED IMPORTED_TARGET gio-unix-2.0)
pkg_check_modules(GDK_PIXBUF REQUIRED IMPORTED_TARGET gdk-pixbuf-2.0)
add_executable(tether_popup_test
    test_popup_actions.cpp
    test_telephony_bus.cpp
    ../src/daemon/app_launcher.cpp
    ../src/daemon/message_popups.cpp
    ../src/daemon/notification.cpp
)
target_link_libraries(tether_popup_test PRIVATE
    tether
    PkgConfig::LIBNOTIFY PkgConfig::GIO_UNIX PkgConfig::GDK_PIXBUF
    GTest::gtest
)
gtest_discover_tests(tether_popup_test)

# The real supervisor thread against a stand-in BlueZ and obexd. It waits out the real reconnect delay.
add_executable(tether_map_test test_map_recovery.cpp)
target_link_libraries(tether_map_test PRIVATE tether GTest::gtest)
gtest_discover_tests(tether_map_test PROPERTIES TIMEOUT 90)

# The ANCS client against a stand-in BlueZ, on a made-up clock.
add_executable(tether_ancs_test test_ancs_recovery.cpp)
target_link_libraries(tether_ancs_test PRIVATE tether GTest::gtest)
gtest_discover_tests(tether_ancs_test PROPERTIES TIMEOUT 60)

# The GNOME Shell extension, as far as it runs without a shell.
find_program(GJS gjs)
if(GJS)
    add_test(NAME ShellExtension.Model
             COMMAND ${GJS} -m "${CMAKE_CURRENT_SOURCE_DIR}/shell_extension_model.js")
    add_test(NAME ShellExtension.Client
             COMMAND ${GJS} -m "${CMAKE_CURRENT_SOURCE_DIR}/shell_extension_client.js")
    set_tests_properties(ShellExtension.Model ShellExtension.Client PROPERTIES TIMEOUT 30)
endif()

# These exercise the actual daemon/CLI in isolated homes, on the daemon's fixed port.
add_executable(tether_container_store_fixture fixtures/container_store.cpp)
target_link_libraries(tether_container_store_fixture PRIVATE tether)
add_library(tether_notify_unavailable SHARED fixtures/notify_unavailable.cpp)
add_executable(tether_headless_test test_headless_runtime.cpp)
target_link_libraries(tether_headless_test PRIVATE tether GTest::gtest_main)
target_compile_definitions(tether_headless_test PRIVATE
    TETHERD_TEST_PATH="$<TARGET_FILE:tetherd>"
    TETHER_CLI_TEST_PATH="$<TARGET_FILE:tether_cli>"
    TETHER_NOTIFY_FIXTURE="$<TARGET_FILE:tether_notify_unavailable>"
)
add_dependencies(tether_headless_test tetherd tether_cli tether_notify_unavailable)
gtest_discover_tests(tether_headless_test PROPERTIES RUN_SERIAL TRUE TIMEOUT 30)

# The same gates the i18n workflow runs, so a missing translation fails here first.
find_program(MSGFMT_EXECUTABLE msgfmt)
if(MSGFMT_EXECUTABLE)
    add_test(NAME po_catalogs COMMAND "${CMAKE_SOURCE_DIR}/po/check-catalogs.sh")
endif()

find_program(XGETTEXT_EXECUTABLE xgettext)
if(XGETTEXT_EXECUTABLE)
    add_test(NAME po_template COMMAND "${CMAKE_SOURCE_DIR}/po/update-pot.sh" --check)
endif()

if(TETHER_X11)
    # Live tests run against $TETHER_TEST_X11_DISPLAY (Xvfb/Xephyr) and skip without it.
    target_sources(tether_test PRIVATE test_x11_clipboard.cpp)
    target_link_libraries(tether_test PRIVATE PkgConfig::X11)
endif()
