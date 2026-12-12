cmake_minimum_required(VERSION 3.24)
project(AiDualOS VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(AIDU_BUILD_UI "Build Qt 6 Widgets UI (requires Qt6 C++ SDK)" ON)
option(AIDU_ENABLE_MULTIMEDIA "Enable native microphone and playback when Qt Multimedia is installed" ON)
option(AIDU_BUILD_TESTS "Build C++ unit and integration tests" ON)

if(MSVC)
    add_compile_options(/W4 /EHsc /utf-8 /Zc:__cplusplus)
    add_compile_definitions(_CRT_SECURE_NO_WARNINGS NOMINMAX WIN32_LEAN_AND_MEAN)
else()
    add_compile_options(-Wall -Wextra -Wpedantic)
endif()

# ---- Core Native Libraries (Zero Qt GUI dependencies) ----
add_library(aidu_core STATIC
    core/crypto/crypto.cpp
    core/ipc/proto_wire.cpp
    core/ipc/framed_transport.cpp
    $<$<PLATFORM_ID:Windows>:core/ipc/transport_win.cpp>
    $<$<PLATFORM_ID:Linux>:core/ipc/transport_linux.cpp>
    core/config_sync/toml_codec.cpp
    core/config_sync/config_sync.cpp
    $<$<PLATFORM_ID:Windows>:core/os_abstraction/os_governor_win.cpp>
    $<$<PLATFORM_ID:Linux>:core/os_abstraction/os_governor_linux.cpp>
    core/telemetry/telemetry.cpp
)
target_include_directories(aidu_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

if(WIN32)
    target_link_libraries(aidu_core PUBLIC bcrypt ws2_32 advapi32 psapi dxgi pdh user32)
else()
    find_package(Threads REQUIRED)
    target_link_libraries(aidu_core PUBLIC Threads::Threads dl)
endif()

# ---- Zone 2: Minimal Elevated Privilege Broker ----
add_executable(aidu-broker
    broker/main.cpp
    broker/scope_verifier.cpp
    broker/audit_log.cpp
    broker/vram_arbiter.cpp
    broker/kill_switch.cpp
    broker/executors/fs_exec.cpp
    broker/executors/proc_exec.cpp
    broker/executors/gui_input_exec.cpp
    broker/executors/vbox_hook_exec.cpp
)
target_link_libraries(aidu-broker PRIVATE aidu_core)
if(WIN32)
    target_link_libraries(aidu-broker PRIVATE wtsapi32 userenv)
endif()

if(WIN32)
    add_executable(aidu-session-helper
        broker/win_session_helper/main.cpp
    )
    target_link_libraries(aidu-session-helper PRIVATE aidu_core user32)
endif()

# ---- Zone 0: Headless Native CLI (`aidu`) ----
add_executable(aidu
    cli/main.cpp
)
target_link_libraries(aidu PRIVATE aidu_core)

# ---- Zone 0: Qt 6 Widgets UI + Custom Cross-Platform Taskbar ----
if(AIDU_BUILD_UI)
    find_package(Qt6 6.5 REQUIRED COMPONENTS Widgets Core Gui Network Svg)
    set(CMAKE_AUTOMOC ON)
    set(CMAKE_AUTOUIC ON)
    set(CMAKE_AUTORCC ON)

    if(AIDU_ENABLE_MULTIMEDIA)
        find_package(Qt6Multimedia 6.5 QUIET)
        if(TARGET Qt6::Multimedia)
            add_library(aidu_ui_audio STATIC ui/audio/voice_audio.cpp ui/audio/voice_audio.hpp)
            target_include_directories(aidu_ui_audio PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
            target_compile_definitions(aidu_ui_audio PUBLIC AIDU_HAS_MULTIMEDIA)
            target_link_libraries(aidu_ui_audio PUBLIC Qt6::Core PRIVATE Qt6::Multimedia)
        endif()
    endif()

    add_library(aidu_desktop STATIC
        ui/ipc/git_mcp.cpp
        ui/shell/main_window.cpp
        ui/shell/project_dialog.cpp
        ui/shell/sidebar_panel.cpp
        ui/ipc/ui_ipc_client.cpp
        ui/theme/theme_tokens.cpp
        ui/theme/icon_library.cpp
        ui/layout/harmonic_grid_layout.cpp
        ui/animation/animation_engine.cpp
        ui/panels/workspace_panel.cpp
        ui/panels/project_inspector.cpp
        ui/panels/terminal_pane.cpp
        ui/panels/git_diff_panel.cpp
        ui/panels/integrations_hub_panel.cpp
        ui/panels/settings_routing_panel.cpp
        ui/panels/optimization_panel.cpp
        ui/panels/chat_provider_panel.cpp
        ui/panels/manual_models_panel.cpp
        ui/panels/gguf_panel.cpp
        ui/panels/taskbar/taskbar_window.cpp
        ui/panels/taskbar/ecosystem_section.cpp
        ui/panels/taskbar/host_os_section.cpp
        $<$<PLATFORM_ID:Windows>:ui/panels/taskbar/backend_win32.cpp>
        $<$<PLATFORM_ID:Linux>:ui/panels/taskbar/backend_x11.cpp>
        $<$<PLATFORM_ID:Linux>:ui/panels/taskbar/backend_wayland.cpp>
        ui/widgets/vram_approval_dialog.cpp
        ui/widgets/model_picker_popup.cpp
    )
    add_executable(aidu-ui ui/main.cpp)
    target_link_libraries(aidu-ui PRIVATE aidu_desktop)
    target_link_libraries(aidu_desktop PUBLIC aidu_core Qt6::Widgets Qt6::Core Qt6::Gui Qt6::Network Qt6::Svg)
    configure_file(ui/weights_worker.py ui/weights_worker.py COPYONLY)
    if(TARGET aidu_ui_audio)
        target_link_libraries(aidu_desktop PUBLIC aidu_ui_audio)
    endif()
    if(WIN32)
        target_link_libraries(aidu_desktop PUBLIC dwmapi user32)
        if(MSVC)
            target_link_options(aidu-ui PRIVATE /SUBSYSTEM:WINDOWS /ENTRY:mainCRTStartup)
        endif()
        get_filename_component(AIDU_QT_PREFIX "${Qt6_DIR}/../../.." ABSOLUTE)
        find_program(WINDEPLOYQT_EXE windeployqt HINTS "${AIDU_QT_PREFIX}/bin")
        if(WINDEPLOYQT_EXE)
            add_custom_command(TARGET aidu-ui POST_BUILD
                COMMAND "${WINDEPLOYQT_EXE}" --no-translations --no-opengl-sw --no-system-d3d-compiler "$<TARGET_FILE:aidu-ui>"
                COMMENT "Deploying Qt 6 runtime DLLs for aidu-ui.exe"
            )
            if(EXISTS "${AIDU_QT_PREFIX}/plugins/platforms/qoffscreen.dll")
                add_custom_command(TARGET aidu-ui POST_BUILD
                    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:aidu-ui>/platforms"
                    COMMAND ${CMAKE_COMMAND} -E copy_if_different
                        "${AIDU_QT_PREFIX}/plugins/platforms/qoffscreen.dll"
                        "$<TARGET_FILE_DIR:aidu-ui>/platforms/qoffscreen.dll"
                )
            endif()
        endif()
    endif()
endif()

# ---- C++ Tests ----
if(AIDU_BUILD_TESTS)
    enable_testing()
    set(AIDU_TEST_CONFIG "${CMAKE_CURRENT_SOURCE_DIR}/config.desktop.example.toml")
    add_executable(aidu_cpp_tests
        tests/cpp/test_main.cpp
        tests/cpp/test_crypto.cpp
        tests/cpp/test_proto_ipc.cpp
        tests/cpp/test_config_sync.cpp
        tests/cpp/test_broker.cpp
        tests/cpp/test_os_governor.cpp
        broker/scope_verifier.cpp
        broker/audit_log.cpp
        broker/vram_arbiter.cpp
        broker/kill_switch.cpp
        broker/executors/fs_exec.cpp
        broker/executors/proc_exec.cpp
    )
    target_link_libraries(aidu_cpp_tests PRIVATE aidu_core)
    target_compile_definitions(aidu_cpp_tests PRIVATE AIDU_TEST_CONFIG="${AIDU_TEST_CONFIG}")
    add_test(NAME aidu_cpp_suite COMMAND aidu_cpp_tests)
    if(AIDU_BUILD_UI)
        add_executable(aidu_desktop_settings_probe tests/cpp/desktop_settings_probe.cpp)
        target_link_libraries(aidu_desktop_settings_probe PRIVATE aidu_desktop)
        add_test(NAME aidu_desktop_settings COMMAND aidu_desktop_settings_probe "${AIDU_TEST_CONFIG}")
        set_tests_properties(aidu_desktop_settings PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 35)
        if(WIN32)
            set_property(TEST aidu_desktop_settings APPEND PROPERTY ENVIRONMENT "QT_QPA_FONTDIR=$ENV{SystemRoot}/Fonts")
        endif()
        add_executable(aidu_git_merge_test
            tests/cpp/git_merge_preview_probe.cpp
            ui/panels/git_diff_panel.cpp
            ui/theme/icon_library.cpp
        )
        target_link_libraries(aidu_git_merge_test PRIVATE Qt6::Widgets Qt6::Core Qt6::Gui Qt6::Svg)
        target_include_directories(aidu_git_merge_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
        add_test(NAME aidu_git_merge_preview COMMAND aidu_git_merge_test)
        set_tests_properties(aidu_git_merge_preview PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
        add_executable(aidu_chat_provider_probe
            tests/cpp/chat_provider_probe.cpp
            ui/panels/gguf_panel.cpp
            ui/panels/chat_provider_panel.cpp
            ui/panels/manual_models_panel.cpp
        )
        target_link_libraries(aidu_chat_provider_probe PRIVATE aidu_core Qt6::Widgets Qt6::Network)
        add_test(NAME aidu_chat_provider COMMAND aidu_chat_provider_probe "${AIDU_TEST_CONFIG}")
        set_tests_properties(aidu_chat_provider PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 20)
        if(WIN32)
            set_property(TEST aidu_chat_provider APPEND PROPERTY ENVIRONMENT "QT_QPA_FONTDIR=$ENV{SystemRoot}/Fonts")
        endif()
        add_executable(aidu_ui_cancel_probe
            tests/cpp/ui_cancel_probe.cpp
            ui/ipc/ui_ipc_client.cpp
        )
        target_link_libraries(aidu_ui_cancel_probe PRIVATE aidu_core Qt6::Core)
        add_executable(aidu_workspace_scroll_probe
            ui/panels/chat_provider_panel.cpp
            ui/ipc/git_mcp.cpp
            tests/cpp/workspace_scroll_probe.cpp
            ui/animation/animation_engine.cpp
            ui/panels/workspace_panel.cpp
            ui/panels/gguf_panel.cpp
            ui/panels/project_inspector.cpp
            ui/widgets/model_picker_popup.cpp
            ui/ipc/ui_ipc_client.cpp
            ui/theme/icon_library.cpp
            ui/theme/theme_tokens.cpp
        )
        target_link_libraries(aidu_workspace_scroll_probe PRIVATE aidu_core Qt6::Widgets Qt6::Core Qt6::Gui Qt6::Network Qt6::Svg)
        add_test(NAME aidu_workspace_scroll COMMAND aidu_workspace_scroll_probe "${AIDU_TEST_CONFIG}")
        set_tests_properties(aidu_workspace_scroll PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
        if(WIN32)
            set_property(TEST aidu_workspace_scroll APPEND PROPERTY ENVIRONMENT "QT_QPA_FONTDIR=$ENV{SystemRoot}/Fonts")
        endif()
        add_executable(aidu_workspace_activity_probe
            ui/panels/chat_provider_panel.cpp
            ui/ipc/git_mcp.cpp
            tests/cpp/workspace_activity_probe.cpp
            ui/animation/animation_engine.cpp
            ui/panels/workspace_panel.cpp
            ui/panels/gguf_panel.cpp
            ui/panels/project_inspector.cpp
            ui/widgets/model_picker_popup.cpp
            ui/ipc/ui_ipc_client.cpp
            ui/theme/icon_library.cpp
            ui/theme/theme_tokens.cpp
        )
        target_link_libraries(aidu_workspace_activity_probe PRIVATE aidu_core Qt6::Widgets Qt6::Core Qt6::Gui Qt6::Network Qt6::Svg)
        if(TARGET aidu_ui_audio)
            target_link_libraries(aidu_workspace_scroll_probe PRIVATE aidu_ui_audio)
            target_link_libraries(aidu_workspace_activity_probe PRIVATE aidu_ui_audio)
            add_executable(aidu_voice_audio_probe tests/cpp/voice_audio_probe.cpp)
            target_link_libraries(aidu_voice_audio_probe PRIVATE aidu_ui_audio Qt6::Gui)
            add_test(NAME aidu_voice_pcm_wave COMMAND aidu_voice_audio_probe)
            set_tests_properties(aidu_voice_pcm_wave PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
        endif()
        add_executable(aidu_project_inspector_probe
            tests/cpp/project_inspector_probe.cpp
            ui/panels/project_inspector.cpp
            ui/theme/icon_library.cpp
            ui/theme/theme_tokens.cpp
        )
        target_include_directories(aidu_project_inspector_probe PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
        target_link_libraries(aidu_project_inspector_probe PRIVATE aidu_core Qt6::Widgets Qt6::Core Qt6::Gui Qt6::Svg)
        add_test(NAME aidu_project_inspector COMMAND aidu_project_inspector_probe)
        set_tests_properties(aidu_project_inspector PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    endif()
endif()
