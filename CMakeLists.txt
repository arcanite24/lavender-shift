# Lavender Shift - Forza Horizon 2 (Xbox 360) on ShiftGlue
#
# Stage 0 reference build: the SDK's own project template, with the
# boilerplate in cmake/rexglue.cmake (from `rexglue init`, pointed at
# .local/generated and passing --xex_apply_patches=true to codegen).

cmake_minimum_required(VERSION 3.25)
project(lavender_shift LANGUAGES C CXX)

# Guard against empty Release optimization flags (e.g. Clang on Windows
# initialized from a cached preset or environment with blank *_FLAGS_RELEASE),
# which silently compiles generated PPC code and the host bridge at -O0.
if(CMAKE_BUILD_TYPE STREQUAL "Release" AND NOT MSVC AND
   CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    if(NOT CMAKE_CXX_FLAGS_RELEASE MATCHES "(^| )-O([1-3s]|fast)($| )")
        message(WARNING "CMAKE_CXX_FLAGS_RELEASE ('${CMAKE_CXX_FLAGS_RELEASE}') lacks optimization flags; forcing '-O3 -DNDEBUG'")
        set(CMAKE_CXX_FLAGS_RELEASE "-O3 -DNDEBUG" CACHE STRING "Flags used by the CXX compiler during RELEASE builds." FORCE)
    endif()
    if(NOT CMAKE_C_FLAGS_RELEASE MATCHES "(^| )-O([1-3s]|fast)($| )")
        message(WARNING "CMAKE_C_FLAGS_RELEASE ('${CMAKE_C_FLAGS_RELEASE}') lacks optimization flags; forcing '-O3 -DNDEBUG'")
        set(CMAKE_C_FLAGS_RELEASE "-O3 -DNDEBUG" CACHE STRING "Flags used by the C compiler during RELEASE builds." FORCE)
    endif()
endif()

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# ShiftGlue compiles its lightweight per-frame counters out of Release unless
# this is defined; Stage 0 is a measuring build (--perf_log_csv), as Pinyon
# Shift's builds are.
option(LAVENDER_SHIFT_PERF_COUNTERS "Compile ShiftGlue's per-frame perf counters" ON)
if(LAVENDER_SHIFT_PERF_COUNTERS)
    add_compile_definitions(REXGLUE_ENABLE_PERF_COUNTERS)
endif()

if(WIN32)
    set(SDL_HIDAPI_LIBUSB OFF CACHE BOOL "Disable optional libusb HID backend on Windows" FORCE)
    set(LIBC_HAS_ITOA "" CACHE INTERNAL "SDL fails to link the probed itoa")
endif()

include(cmake/rexglue.cmake)

set(LAVENDER_SHIFT_FORZATECH_RENDER_SOURCE_DIR "" CACHE PATH
    "Optional path to a sibling shift-engine checkout providing libs/forzatech_render")
if(NOT LAVENDER_SHIFT_FORZATECH_RENDER_SOURCE_DIR AND
   EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../shift-engine/libs/forzatech_render/include/shift/forzatech_render_api.h")
    get_filename_component(LAVENDER_SHIFT_FORZATECH_RENDER_SOURCE_DIR
        "${CMAKE_CURRENT_SOURCE_DIR}/../shift-engine" ABSOLUTE)
endif()
if(LAVENDER_SHIFT_FORZATECH_RENDER_SOURCE_DIR AND
   EXISTS "${LAVENDER_SHIFT_FORZATECH_RENDER_SOURCE_DIR}/libs/forzatech_render/include/shift/forzatech_render_api.h")
    set(LAVENDER_SHIFT_HAS_FORZATECH_RENDER TRUE)
    if(WIN32)
        set(LAVENDER_SHIFT_FORZATECH_RENDER_DEFAULT_DLL
            "${LAVENDER_SHIFT_FORZATECH_RENDER_SOURCE_DIR}/build/libs/forzatech_render/shift_forzatech_render.dll")
    elseif(APPLE)
        set(LAVENDER_SHIFT_FORZATECH_RENDER_DEFAULT_DLL
            "${LAVENDER_SHIFT_FORZATECH_RENDER_SOURCE_DIR}/build/libs/forzatech_render/libshift_forzatech_render.dylib")
    elseif(ANDROID)
        set(LAVENDER_SHIFT_FORZATECH_RENDER_DEFAULT_DLL
            "${LAVENDER_SHIFT_FORZATECH_RENDER_SOURCE_DIR}/out/android-arm64-forzatech/libs/forzatech_render/libshift_forzatech_render.so")
    else()
        set(LAVENDER_SHIFT_FORZATECH_RENDER_DEFAULT_DLL
            "${LAVENDER_SHIFT_FORZATECH_RENDER_SOURCE_DIR}/build/libs/forzatech_render/libshift_forzatech_render.so")
    endif()
    message(STATUS "ForzaTech native renderer bridge enabled: ${LAVENDER_SHIFT_FORZATECH_RENDER_SOURCE_DIR}")
else()
    set(LAVENDER_SHIFT_HAS_FORZATECH_RENDER FALSE)
endif()

if(LAVENDER_SHIFT_FORZATECH_RENDER_SOURCE_DIR AND
   EXISTS "${LAVENDER_SHIFT_FORZATECH_RENDER_SOURCE_DIR}/libs/forzatech_audio/include/shift/forzatech_audio_api.h")
    set(LAVENDER_SHIFT_HAS_FORZATECH_AUDIO TRUE)
    if(WIN32)
        set(LAVENDER_SHIFT_FORZATECH_AUDIO_DEFAULT_DLL
            "${LAVENDER_SHIFT_FORZATECH_RENDER_SOURCE_DIR}/build/libs/forzatech_audio/shift_forzatech_audio.dll")
    elseif(APPLE)
        set(LAVENDER_SHIFT_FORZATECH_AUDIO_DEFAULT_DLL
            "${LAVENDER_SHIFT_FORZATECH_RENDER_SOURCE_DIR}/build/libs/forzatech_audio/libshift_forzatech_audio.dylib")
    elseif(ANDROID)
        set(LAVENDER_SHIFT_FORZATECH_AUDIO_DEFAULT_DLL
            "${LAVENDER_SHIFT_FORZATECH_RENDER_SOURCE_DIR}/out/android-arm64-forzatech/libs/forzatech_audio/libshift_forzatech_audio.so")
    else()
        set(LAVENDER_SHIFT_FORZATECH_AUDIO_DEFAULT_DLL
            "${LAVENDER_SHIFT_FORZATECH_RENDER_SOURCE_DIR}/build/libs/forzatech_audio/libshift_forzatech_audio.so")
    endif()
    message(STATUS "ForzaTech native audio bridge enabled: ${LAVENDER_SHIFT_FORZATECH_RENDER_SOURCE_DIR}")
else()
    set(LAVENDER_SHIFT_HAS_FORZATECH_AUDIO FALSE)
endif()

if(NOT LAVENDER_SHIFT_HOST_TESTS_ONLY)
set(LAVENDER_SHIFT_SOURCES
    src/main.cpp
    src/cpu_baseline_guard.cpp
    src/lavender_shift_app.cpp
    src/auto_start.cpp
    src/head_tracking/head_tracking.cpp
    src/telemetry/forza_dash.cpp
    src/telemetry/telemetry_out.cpp
    src/telemetry/telemetry_probe.cpp
    src/diagnostics.cpp
    src/diagnostics/cpu_profiler.cpp
    src/diagnostics/frame_profiler.cpp
    src/diagnostics/session_recorder_core.cpp
    src/diagnostics/session_recorder.cpp
    src/platform/host_platform.cpp
    src/platform/sha256.cpp
    ${LAVENDER_SHIFT_SDK_SOURCE_DIR}/thirdparty/crypto/sha256.cpp
    src/native_renderer/forzatech_bridge/forzatech_bridge.cpp
    src/native_renderer/forzatech_bridge/parity_bundle_writer.cpp
    src/native_renderer/forzatech_bridge/presentation_showroom.cpp
    src/native_renderer/guest_output_renderer.cpp
    src/native_renderer/shader_capture.cpp
    src/native_renderer/ui4_bridge/ui4_texture_registry.cpp
    src/native_renderer/ui4_bridge/ui4_livery_baker.cpp
    src/native_renderer/ui4_bridge/ui4_profile_thumbnail.cpp
    src/native_renderer/ui4_bridge/ui4_thumbnail_writeback.cpp
    src/native_renderer/ui4_bridge/ui4_command_recorder.cpp
    src/native_renderer/ui4_bridge/ui4_passive_hooks.cpp
    src/native_audio/forzatech_audio_bridge.cpp
    src/fh2_render_test.cpp
    src/stall_dump.cpp
    src/save_backups.cpp
    src/save_sync.cpp
    src/save/profile_body.cpp
    src/save/live_profile.cpp
    src/fixed_steps.cpp
    src/frame_rate.cpp
    src/install_paths.cpp
    src/cheats.cpp
    src/cheats_actions.cpp
    src/cheats_map.cpp
    src/dlc_token_unlocks.cpp
    src/dlc_treasure_map.cpp
    src/hud_toggle.cpp
    src/achievements/fh2_achievements.cpp
    src/achievements/achievement_progress.cpp
    src/achievements/achievement_strings.cpp
    src/gamma_hooks.cpp
    src/guest_native/guest_native.cpp
    src/guest_native/crt_math.cpp
    src/guest_native/lzx_decoder.cpp
    src/guest_native/fmod_output.cpp
    src/guest_native/fmod_dsp.cpp
    src/guest_native/fmod_reverb.cpp
    src/guest_native/fmod_stereo.cpp
    src/guest_native/voice_chat.cpp
    src/guest_native/loading_screen.cpp
    src/guest_native/title_waits.cpp
    src/guest_native/audio_update.cpp
    src/guest_native/ui_update.cpp
    src/guest_native/ui4_passive_ppc_hooks.cpp
    src/guest_native/scene_cull.cpp
    src/guest_native/car_physics.cpp
    src/guest_native/retire_code.cpp
    src/guest_native/reference_verify.cpp
    src/guest_native/region_oracle.cpp
    src/ring_wait.cpp
    src/runtime_guards.cpp
    src/simulation_hooks.cpp
    src/graphics_hooks.cpp
    src/render_settings.cpp
    src/dev_options.cpp
    src/ai_driver.cpp
    src/manual_save.cpp
    src/audio_mix.cpp
    src/trainer.cpp
    src/camera_editor.cpp
    src/cvar_cycle.cpp
    src/movie_hooks.cpp
    src/oracle_trace.cpp
    src/pause_menu_hooks.cpp
    src/wide_view.cpp
    src/ui/photo_export.cpp
    src/ui/png_writer.cpp
    src/ui/bug_report_capture.cpp
    src/ui/cpu_profiler_overlay.cpp
    src/ui/debug_hud_panel.cpp
    src/ui/session_overlay.cpp
    src/config/host_config.cpp
    src/mods/data_patches.cpp
    src/mods/immersive_camera.cpp
    src/mods/mods.cpp
    src/mods/archive_checks.cpp
    src/mods/overlay_device.cpp
    src/mod/mod_host.cpp
    src/mod/overlay_device.cpp
    src/ui/ui_strings.cpp
    src/ui/fh2_ui_api.cpp
    src/platform/display_hdr.cpp
    src/platform/graphics_probe.cpp
    src/platform/hardware_profile.cpp
    src/ui/frame_inspector.cpp
    src/ui/achievement_icons.cpp
    src/ui/achievements_menu.cpp
    src/ui/host_style.cpp
    src/ui/music.cpp
    src/ui/settings_menu.cpp
    src/ui/touch_pad.cpp
    src/ui/xam_dialogs.cpp
    src/ui/hostui/bitmap_font.cpp
    src/ui/hostui/fh1_archive.cpp
    src/ui/hostui/glyph_atlas.cpp
    src/ui/hostui/host_ui.cpp
    src/ui/hostui/menu.cpp
    src/ui/hostui/pad_glyphs.cpp
    src/ui/hostui/ui4_menu_renderer.cpp
    src/ui/hostui/ui4_scene_loader.cpp
    src/ui/hostui/vector_font.cpp
    src/ui/hostui/xds_texture.cpp
)

if(WIN32)
    list(APPEND LAVENDER_SHIFT_SOURCES src/crash_reporter_win.cpp src/hitch_sampler_win.cpp)
else()
    list(APPEND LAVENDER_SHIFT_SOURCES src/crash_reporter_posix.cpp src/hitch_sampler_posix.cpp)
endif()

if(WIN32)
    add_executable(lavender_shift WIN32 ${LAVENDER_SHIFT_SOURCES})
elseif(ANDROID)
    # SDL's activity loads the game as libmain.so and calls its SDL_main; the
    # runtime, the GPU plugin and the facades are libraries beside it
    # (docs/ANDROID.md). Every generated function is a default-visibility
    # weak symbol, so in a shared library each call between them would go
    # through the PLT; bind them to their definitions here, as Pinyon Shift
    # does.
    add_library(lavender_shift SHARED ${LAVENDER_SHIFT_SOURCES})
    set_target_properties(lavender_shift PROPERTIES OUTPUT_NAME main)
    target_link_options(lavender_shift PRIVATE -Wl,-Bsymbolic-functions)
    set(LAVENDER_SHIFT_SYMBOL_ORDER_FILE "" CACHE FILEPATH
        "Optional lld symbol ordering file for libmain (from a probe build); empty for none")
    if(LAVENDER_SHIFT_SYMBOL_ORDER_FILE)
        target_link_options(lavender_shift PRIVATE
            "-Wl,--symbol-ordering-file=${LAVENDER_SHIFT_SYMBOL_ORDER_FILE}"
            -Wl,--no-warn-symbol-ordering)
        set_property(TARGET lavender_shift APPEND PROPERTY LINK_DEPENDS
            "${LAVENDER_SHIFT_SYMBOL_ORDER_FILE}")
    endif()
else()
    add_executable(lavender_shift ${LAVENDER_SHIFT_SOURCES})
endif()

# The SDK injects rex_app.cpp into the game target; ImGui stays a private SDK
# dependency, so its headers come from the source tree, and rex/version.h is
# configured into the SDK's sub-build (as in Pinyon Shift's CMake).
target_include_directories(lavender_shift PRIVATE
    "${LAVENDER_SHIFT_SDK_SOURCE_DIR}"
    "${LAVENDER_SHIFT_SDK_SOURCE_DIR}/thirdparty/imgui"
    "${LAVENDER_SHIFT_SDK_SOURCE_DIR}/thirdparty/renderdoc"
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/src")
if(REXSDK_DIR)
    set_property(SOURCE "${REXGLUE_SHARE_DIR}/rex_app.cpp" APPEND PROPERTY
        INCLUDE_DIRECTORIES "${CMAKE_CURRENT_BINARY_DIR}/rexglue-sdk/include")
endif()

# rexgpu-fh1 is ShiftGlue's Xenos (PM4) GPU plugin: the Stage 0 path.
rexglue_setup_target(lavender_shift GPU_PLUGINS fh1)
# The crash reporter writes minidumps and symbolized stacks.
if(WIN32)
    target_link_libraries(lavender_shift PRIVATE dbghelp ws2_32)
    set(_lavender_win_manifest "${CMAKE_CURRENT_SOURCE_DIR}/config/lavender-shift-windows.manifest")
    target_link_options(lavender_shift PRIVATE
        "LINKER:/MANIFEST:EMBED"
        "LINKER:/MANIFESTINPUT:${_lavender_win_manifest}")
    set_property(TARGET lavender_shift APPEND PROPERTY LINK_DEPENDS "${_lavender_win_manifest}")
endif()

if(LAVENDER_SHIFT_HAS_FORZATECH_RENDER)
    target_include_directories(lavender_shift PRIVATE
        "${LAVENDER_SHIFT_FORZATECH_RENDER_SOURCE_DIR}/libs/forzatech_render/include")
    target_compile_definitions(lavender_shift PRIVATE
        LAVENDER_SHIFT_HAS_FORZATECH_RENDER=1
        LAVENDER_SHIFT_FORZATECH_RENDER_DEFAULT_DLL="${LAVENDER_SHIFT_FORZATECH_RENDER_DEFAULT_DLL}")
    if(EXISTS "${LAVENDER_SHIFT_FORZATECH_RENDER_DEFAULT_DLL}")
        get_filename_component(_lavender_ft_dll_name "${LAVENDER_SHIFT_FORZATECH_RENDER_DEFAULT_DLL}" NAME)
        add_custom_target(lavender_shift_stage_forzatech_render ALL
            COMMAND ${CMAKE_COMMAND}
                "-DSOURCE=${LAVENDER_SHIFT_FORZATECH_RENDER_DEFAULT_DLL}"
                "-DDESTINATION=$<TARGET_FILE_DIR:lavender_shift>/${_lavender_ft_dll_name}"
                -P "${LAVENDER_SHIFT_STAGE_FILE_SCRIPT}"
            DEPENDS lavender_shift "${LAVENDER_SHIFT_FORZATECH_RENDER_DEFAULT_DLL}"
            COMMENT "Staging ${_lavender_ft_dll_name} beside lavender_shift"
            VERBATIM)
    endif()
endif()
if(LAVENDER_SHIFT_HAS_FORZATECH_AUDIO)
    target_include_directories(lavender_shift PRIVATE
        "${LAVENDER_SHIFT_FORZATECH_RENDER_SOURCE_DIR}/libs/forzatech_audio/include")
    target_compile_definitions(lavender_shift PRIVATE
        LAVENDER_SHIFT_HAS_FORZATECH_AUDIO=1
        LAVENDER_SHIFT_FORZATECH_AUDIO_DEFAULT_DLL="${LAVENDER_SHIFT_FORZATECH_AUDIO_DEFAULT_DLL}")
    if(EXISTS "${LAVENDER_SHIFT_FORZATECH_AUDIO_DEFAULT_DLL}")
        get_filename_component(_lavender_ft_audio_dll_name "${LAVENDER_SHIFT_FORZATECH_AUDIO_DEFAULT_DLL}" NAME)
        add_custom_target(lavender_shift_stage_forzatech_audio ALL
            COMMAND ${CMAKE_COMMAND}
                "-DSOURCE=${LAVENDER_SHIFT_FORZATECH_AUDIO_DEFAULT_DLL}"
                "-DDESTINATION=$<TARGET_FILE_DIR:lavender_shift>/${_lavender_ft_audio_dll_name}"
                -P "${LAVENDER_SHIFT_STAGE_FILE_SCRIPT}"
            DEPENDS lavender_shift "${LAVENDER_SHIFT_FORZATECH_AUDIO_DEFAULT_DLL}"
            COMMENT "Staging ${_lavender_ft_audio_dll_name} beside lavender_shift"
            VERBATIM)
    endif()
endif()

# The game and the SDK's DLLs use the Visual C++ runtime DLLs. Copies sit
# beside the game (Microsoft's app-local deployment), so it starts on a PC
# without the matching redistributable, as in Pinyon Shift. The developer
# prompt sets VCToolsRedistDir; a prebuilt kit carries the runtime its DLLs
# were built against, and the newer of the two serves both (Microsoft keeps
# it backward compatible). The fetched sysroot has no runtime, so there the
# kit's is the only one.
if(WIN32 AND DEFINED ENV{VCToolsRedistDir})
    set(LAVENDER_SHIFT_VC_REDIST_DIR "$ENV{VCToolsRedistDir}" CACHE PATH
        "Visual C++ redistributable folder of the build toolset")
endif()
if(WIN32 AND (LAVENDER_SHIFT_VC_REDIST_DIR OR LAVENDER_SHIFT_SHIFTGLUE_KIT))
    set(LAVENDER_SHIFT_VC_RUNTIME_DLLS)
    if(LAVENDER_SHIFT_VC_REDIST_DIR)
        file(GLOB LAVENDER_SHIFT_VC_RUNTIME_DLLS
            "${LAVENDER_SHIFT_VC_REDIST_DIR}/x64/Microsoft.VC*.CRT/*.dll")
    endif()
    if(LAVENDER_SHIFT_SHIFTGLUE_KIT AND NOT REXSDK_DIR AND
       EXISTS "${LAVENDER_SHIFT_SHIFTGLUE_KIT}/redist")
        string(JSON _lavender_kit_toolset GET "${_lavender_kit}" msvc_toolset)
        if(NOT LAVENDER_SHIFT_VC_RUNTIME_DLLS OR
           _lavender_kit_toolset VERSION_GREATER "$ENV{VCToolsVersion}")
            file(GLOB LAVENDER_SHIFT_VC_RUNTIME_DLLS "${LAVENDER_SHIFT_SHIFTGLUE_KIT}/redist/*.dll")
        endif()
        string(REGEX MATCH "^[0-9]+\\.[0-9]+" _lavender_kit_runtime "${_lavender_kit_toolset}")
        string(REGEX MATCH "^[0-9]+\\.[0-9]+" _lavender_headers "$ENV{VCToolsVersion}")
        if(NOT LAVENDER_SHIFT_VC_REDIST_DIR AND _lavender_headers AND
           _lavender_kit_runtime VERSION_LESS _lavender_headers)
            message(WARNING "The kit's C++ runtime (${_lavender_kit_toolset}) is older than "
                "the C++ library this build compiles against ($ENV{VCToolsVersion}).")
        endif()
    endif()
    if(LAVENDER_SHIFT_VC_RUNTIME_DLLS)
        add_custom_target(lavender_shift_stage_vc_runtime ALL
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                ${LAVENDER_SHIFT_VC_RUNTIME_DLLS} "$<TARGET_FILE_DIR:lavender_shift>"
            DEPENDS lavender_shift ${LAVENDER_SHIFT_VC_RUNTIME_DLLS}
            COMMENT "Staging the Visual C++ runtime beside lavender_shift"
            VERBATIM)
    endif()
endif()

# Gamepad mappings for controllers SDL does not know by itself: the community
# SDL_GameControllerDB, then Lavender's own (later lines win), joined beside
# the game, where src/lavender_shift_app.cpp points hid_mappings_file.
if(NOT ANDROID)
    set(LAVENDER_SHIFT_GAMEPAD_DB_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/sdl-gamecontrollerdb/gamecontrollerdb.txt"
        "${CMAKE_CURRENT_SOURCE_DIR}/config/gamecontrollerdb-extra.txt")
    add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/gamecontrollerdb.txt"
        COMMAND ${CMAKE_COMMAND}
            "-DSOURCES=${LAVENDER_SHIFT_GAMEPAD_DB_SOURCES}"
            "-DDESTINATION=${CMAKE_CURRENT_BINARY_DIR}/gamecontrollerdb.txt"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/join_files.cmake"
        DEPENDS ${LAVENDER_SHIFT_GAMEPAD_DB_SOURCES}
        COMMENT "Joining the gamepad mappings beside lavender_shift"
        VERBATIM)
    add_custom_target(lavender_shift_gamepad_db ALL
        DEPENDS "${CMAKE_CURRENT_BINARY_DIR}/gamecontrollerdb.txt")
endif()

# The archive helper tools/prepare_shaders.ps1 uses (method-21 ZIP members
# and the patched XEX image), built with the game by tools/build.ps1.
add_executable(lavender_shift_archive_extract EXCLUDE_FROM_ALL
    tools/archive_extract.cpp
    src/archive/fh_archive.cpp
)
target_include_directories(lavender_shift_archive_extract PRIVATE src)
target_link_libraries(lavender_shift_archive_extract PRIVATE rex::runtime)

# Save sync's two-device test (docs/SAVE_SYNC.md), built on its own.
add_executable(lavender_shift_save_sync_test EXCLUDE_FROM_ALL
    tools/save_sync_test.cpp
    src/save_sync.cpp
    src/save_backups.cpp
    src/config/host_config.cpp
)
target_include_directories(lavender_shift_save_sync_test PRIVATE src)
target_link_libraries(lavender_shift_save_sync_test PRIVATE rex::runtime)
if(WIN32)
    add_executable(lavender_shift_thread_sampler EXCLUDE_FROM_ALL tools/thread_sampler.cpp)
    target_link_libraries(lavender_shift_thread_sampler PRIVATE dbghelp)
endif()
endif()  # NOT LAVENDER_SHIFT_HOST_TESTS_ONLY

if(NOT ANDROID)
    enable_testing()

    set(_lavender_test_targets
        bridge_view_policy_tests
        coherent_pose_tests
        readable_page_cache_tests
        fh2_symbols_tests
        host_config_tests
        fh2_car_l4_tests
        fh2_l8_promotion_tests
        nextgen_graphics_policy_tests
        fh2_ui4_bridge_tests
        cpu_profiler_tests
        session_recorder_tests
        forza_dash_tests
        head_tracking_tests
        hostui_tests
        ui4_menu_scene_tests
        pad_chord_tests
        frame_inspector_tests
        loading_screen_aspect_tests
        save_backups_tests
        profile_body_tests
        camera_tuning_tests
        cheats_rework_tests
        fh2_achievements_tests
        overlay_device_tests
        fh2_ui_api_tests
    )

    add_executable(bridge_view_policy_tests
        tests/native_renderer/bridge_view_policy_test.cpp
    )
    target_include_directories(bridge_view_policy_tests PRIVATE src)
    add_test(NAME bridge_view_policy_tests COMMAND bridge_view_policy_tests)

    add_executable(coherent_pose_tests
        tests/native_renderer/coherent_pose_test.cpp
    )
    target_include_directories(coherent_pose_tests PRIVATE src)
    add_test(NAME coherent_pose_tests COMMAND coherent_pose_tests)

    add_executable(readable_page_cache_tests
        tests/native_renderer/readable_page_cache_test.cpp
    )
    target_include_directories(readable_page_cache_tests PRIVATE src)
    add_test(NAME readable_page_cache_tests COMMAND readable_page_cache_tests)

    add_executable(fh2_symbols_tests
        tests/config/fh2_symbols_test.cpp
    )
    target_compile_definitions(fh2_symbols_tests PRIVATE
        LAVENDER_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    add_test(NAME fh2_symbols_tests COMMAND fh2_symbols_tests)

    add_executable(fh2_car_l4_tests
        tests/native_renderer/fh2_car_l4_test.cpp
    )
    target_include_directories(fh2_car_l4_tests PRIVATE src)
    add_test(NAME fh2_car_l4_tests COMMAND fh2_car_l4_tests)

    if(LAVENDER_SHIFT_HAS_FORZATECH_RENDER)
        add_executable(fh2_auth_lighting_tests
            tests/native_renderer/fh2_auth_lighting_test.cpp
        )
        target_include_directories(fh2_auth_lighting_tests PRIVATE
            src
            "${LAVENDER_SHIFT_FORZATECH_RENDER_SOURCE_DIR}/libs/forzatech_render/include")
        add_test(NAME fh2_auth_lighting_tests COMMAND fh2_auth_lighting_tests)

        add_executable(fh2_world_oids_tests
            tests/native_renderer/fh2_world_oids_test.cpp
        )
        target_include_directories(fh2_world_oids_tests PRIVATE
            src
            "${LAVENDER_SHIFT_FORZATECH_RENDER_SOURCE_DIR}/libs/forzatech_render/include")
        add_test(NAME fh2_world_oids_tests COMMAND fh2_world_oids_tests)

        add_executable(fh2_vfx_l5_tests
            tests/native_renderer/fh2_vfx_l5_test.cpp
        )
        target_include_directories(fh2_vfx_l5_tests PRIVATE
            src
            "${LAVENDER_SHIFT_FORZATECH_RENDER_SOURCE_DIR}/libs/forzatech_render/include")
        add_test(NAME fh2_vfx_l5_tests COMMAND fh2_vfx_l5_tests)

        add_executable(fh2_hud_l6_tests
            tests/native_renderer/fh2_hud_l6_test.cpp
        )
        target_include_directories(fh2_hud_l6_tests PRIVATE
            src
            "${LAVENDER_SHIFT_FORZATECH_RENDER_SOURCE_DIR}/libs/forzatech_render/include")
        add_test(NAME fh2_hud_l6_tests COMMAND fh2_hud_l6_tests)

        add_executable(fh2_world_markers_tests
            tests/native_renderer/fh2_world_markers_test.cpp
        )
        target_include_directories(fh2_world_markers_tests PRIVATE
            src
            "${LAVENDER_SHIFT_FORZATECH_RENDER_SOURCE_DIR}/libs/forzatech_render/include")
        add_test(NAME fh2_world_markers_tests COMMAND fh2_world_markers_tests)

        list(APPEND _lavender_test_targets
            fh2_auth_lighting_tests
            fh2_world_oids_tests
            fh2_vfx_l5_tests
            fh2_hud_l6_tests
            fh2_world_markers_tests
        )
    endif()

    if(LAVENDER_SHIFT_HAS_FORZATECH_RENDER AND LAVENDER_SHIFT_HAS_FORZATECH_AUDIO)
        add_executable(fh2_audio_l7_tests
            tests/native_audio/fh2_audio_l7_test.cpp
        )
        target_include_directories(fh2_audio_l7_tests PRIVATE
            src
            "${LAVENDER_SHIFT_FORZATECH_RENDER_SOURCE_DIR}/libs/forzatech_audio/include"
            "${LAVENDER_SHIFT_FORZATECH_RENDER_SOURCE_DIR}/libs/forzatech_render/include")
        add_test(NAME fh2_audio_l7_tests COMMAND fh2_audio_l7_tests)
        list(APPEND _lavender_test_targets fh2_audio_l7_tests)
    endif()

    add_executable(fh2_l8_promotion_tests
        tests/native_renderer/fh2_l8_promotion_test.cpp
    )
    target_include_directories(fh2_l8_promotion_tests PRIVATE src)
    add_test(NAME fh2_l8_promotion_tests COMMAND fh2_l8_promotion_tests)

    add_executable(nextgen_graphics_policy_tests
        tests/native_renderer/nextgen_graphics_policy_test.cpp
        src/native_renderer/forzatech_bridge/parity_bundle_writer.cpp
    )
    target_include_directories(nextgen_graphics_policy_tests PRIVATE src)
    if(LAVENDER_SHIFT_HAS_FORZATECH_RENDER)
        target_include_directories(nextgen_graphics_policy_tests PRIVATE
            "${LAVENDER_SHIFT_FORZATECH_RENDER_SOURCE_DIR}/libs/forzatech_render/include")
        target_compile_definitions(nextgen_graphics_policy_tests PRIVATE
            LAVENDER_SHIFT_HAS_FORZATECH_RENDER=1)
    endif()
    target_link_libraries(nextgen_graphics_policy_tests PRIVATE rex::runtime)
    if(WIN32)
        add_custom_command(TARGET nextgen_graphics_policy_tests POST_BUILD
            COMMAND ${CMAKE_COMMAND}
                "-DSOURCE=$<TARGET_FILE:rex::runtime>"
                "-DDESTINATION=$<TARGET_FILE_DIR:nextgen_graphics_policy_tests>/$<TARGET_FILE_NAME:rex::runtime>"
                -P "${LAVENDER_SHIFT_STAGE_FILE_SCRIPT}"
            COMMENT "Staging rexruntime.dll beside nextgen_graphics_policy_tests"
            VERBATIM)
    endif()
    add_test(NAME nextgen_graphics_policy_tests COMMAND nextgen_graphics_policy_tests)

    add_executable(fh2_ui4_bridge_tests
        tests/native_renderer/ui4_command_recorder_test.cpp
        src/native_renderer/forzatech_bridge/presentation_showroom.cpp
        src/native_renderer/ui4_bridge/ui4_texture_registry.cpp
        src/native_renderer/ui4_bridge/ui4_livery_baker.cpp
        src/native_renderer/ui4_bridge/ui4_profile_thumbnail.cpp
        src/native_renderer/ui4_bridge/ui4_thumbnail_writeback.cpp
        src/native_renderer/ui4_bridge/ui4_command_recorder.cpp
        src/native_renderer/ui4_bridge/ui4_passive_hooks.cpp
        src/ui/hostui/xds_texture.cpp
    )
    target_include_directories(fh2_ui4_bridge_tests PRIVATE src)
    target_compile_definitions(fh2_ui4_bridge_tests PRIVATE
        LAVENDER_UI4_FULL_SLICE_CPP_TESTS=1)
    if(LAVENDER_SHIFT_HAS_FORZATECH_RENDER)
        target_include_directories(fh2_ui4_bridge_tests PRIVATE
            "${LAVENDER_SHIFT_FORZATECH_RENDER_SOURCE_DIR}/libs/forzatech_render/include")
        target_compile_definitions(fh2_ui4_bridge_tests PRIVATE
            LAVENDER_SHIFT_HAS_FORZATECH_RENDER=1)
    endif()
    target_link_libraries(fh2_ui4_bridge_tests PRIVATE rex::runtime)
    if(WIN32)
        add_custom_command(TARGET fh2_ui4_bridge_tests POST_BUILD
            COMMAND ${CMAKE_COMMAND}
                "-DSOURCE=$<TARGET_FILE:rex::runtime>"
                "-DDESTINATION=$<TARGET_FILE_DIR:fh2_ui4_bridge_tests>/$<TARGET_FILE_NAME:rex::runtime>"
                -P "${LAVENDER_SHIFT_STAGE_FILE_SCRIPT}"
            COMMENT "Staging rexruntime.dll beside fh2_ui4_bridge_tests"
            VERBATIM)
    endif()
    add_test(NAME fh2_ui4_bridge_tests COMMAND fh2_ui4_bridge_tests)

    add_executable(cpu_profiler_tests
        tests/diagnostics/cpu_profiler_test.cpp
        src/diagnostics/cpu_profiler.cpp
    )
    target_include_directories(cpu_profiler_tests PRIVATE src)
    target_link_libraries(cpu_profiler_tests PRIVATE rex::runtime)
    if(WIN32)
        add_custom_command(TARGET cpu_profiler_tests POST_BUILD
            COMMAND ${CMAKE_COMMAND}
                "-DSOURCE=$<TARGET_FILE:rex::runtime>"
                "-DDESTINATION=$<TARGET_FILE_DIR:cpu_profiler_tests>/$<TARGET_FILE_NAME:rex::runtime>"
                -P "${LAVENDER_SHIFT_STAGE_FILE_SCRIPT}"
            COMMENT "Staging rexruntime.dll beside cpu_profiler_tests"
            VERBATIM)
    endif()
    add_test(NAME cpu_profiler_tests COMMAND cpu_profiler_tests)

    add_executable(session_recorder_tests
        tests/diagnostics/session_recorder_test.cpp
        src/diagnostics/session_recorder_core.cpp
    )
    target_include_directories(session_recorder_tests PRIVATE src)
    add_test(NAME session_recorder_tests COMMAND session_recorder_tests)

    add_executable(host_config_tests
        tests/config/host_config_test.cpp
        src/config/host_config.cpp
    )
    target_include_directories(host_config_tests PRIVATE src)
    add_test(NAME host_config_tests COMMAND host_config_tests)

    add_executable(forza_dash_tests
        tests/telemetry/forza_dash_test.cpp
        src/telemetry/forza_dash.cpp
    )
    target_include_directories(forza_dash_tests PRIVATE src)
    add_test(NAME forza_dash_tests COMMAND forza_dash_tests)

    add_executable(head_tracking_tests
        tests/head_tracking/head_tracking_test.cpp
        src/head_tracking/head_tracking.cpp
    )
    target_include_directories(head_tracking_tests PRIVATE src)
    target_link_libraries(head_tracking_tests PRIVATE rex::runtime)
    if(WIN32)
        target_link_libraries(head_tracking_tests PRIVATE ws2_32)
        add_custom_command(TARGET head_tracking_tests POST_BUILD
            COMMAND ${CMAKE_COMMAND}
                "-DSOURCE=$<TARGET_FILE:rex::runtime>"
                "-DDESTINATION=$<TARGET_FILE_DIR:head_tracking_tests>/$<TARGET_FILE_NAME:rex::runtime>"
                -P "${LAVENDER_SHIFT_STAGE_FILE_SCRIPT}"
            COMMENT "Staging rexruntime.dll beside head_tracking_tests"
            VERBATIM)
    endif()
    add_test(NAME head_tracking_tests COMMAND head_tracking_tests)

    add_executable(hostui_tests
        tests/ui/hostui_test.cpp
        src/ui/hostui/bitmap_font.cpp
        src/ui/hostui/fh1_archive.cpp
        src/ui/hostui/glyph_atlas.cpp
        src/ui/hostui/menu.cpp
        src/ui/hostui/pad_glyphs.cpp
        src/ui/hostui/vector_font.cpp
        src/ui/hostui/xds_texture.cpp
    )
    target_include_directories(hostui_tests PRIVATE src)
    target_link_libraries(hostui_tests PRIVATE rex::runtime)
    if(WIN32)
        add_custom_command(TARGET hostui_tests POST_BUILD
            COMMAND ${CMAKE_COMMAND}
                "-DSOURCE=$<TARGET_FILE:rex::runtime>"
                "-DDESTINATION=$<TARGET_FILE_DIR:hostui_tests>/$<TARGET_FILE_NAME:rex::runtime>"
                -P "${LAVENDER_SHIFT_STAGE_FILE_SCRIPT}"
            COMMENT "Staging rexruntime.dll beside hostui_tests"
            VERBATIM)
    endif()
    add_test(NAME hostui_tests COMMAND hostui_tests)

    add_executable(ui4_menu_scene_tests
        tests/ui/ui4_menu_scene_test.cpp
        src/ui/hostui/ui4_scene_loader.cpp
        src/ui/hostui/fh1_archive.cpp
        src/ui/hostui/xds_texture.cpp
    )
    target_include_directories(ui4_menu_scene_tests PRIVATE src)
    target_link_libraries(ui4_menu_scene_tests PRIVATE rex::runtime)
    if(WIN32)
        add_custom_command(TARGET ui4_menu_scene_tests POST_BUILD
            COMMAND ${CMAKE_COMMAND}
                "-DSOURCE=$<TARGET_FILE:rex::runtime>"
                "-DDESTINATION=$<TARGET_FILE_DIR:ui4_menu_scene_tests>/$<TARGET_FILE_NAME:rex::runtime>"
                -P "${LAVENDER_SHIFT_STAGE_FILE_SCRIPT}"
            COMMENT "Staging rexruntime.dll beside ui4_menu_scene_tests"
            VERBATIM)
    endif()
    add_test(NAME ui4_menu_scene_tests COMMAND ui4_menu_scene_tests
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")

    add_executable(pad_chord_tests
        tests/input/pad_chord_test.cpp
    )
    target_link_libraries(pad_chord_tests PRIVATE rex::runtime)
    if(WIN32)
        add_custom_command(TARGET pad_chord_tests POST_BUILD
            COMMAND ${CMAKE_COMMAND}
                "-DSOURCE=$<TARGET_FILE:rex::runtime>"
                "-DDESTINATION=$<TARGET_FILE_DIR:pad_chord_tests>/$<TARGET_FILE_NAME:rex::runtime>"
                -P "${LAVENDER_SHIFT_STAGE_FILE_SCRIPT}"
            COMMENT "Staging rexruntime.dll beside pad_chord_tests"
            VERBATIM)
    endif()
    add_test(NAME pad_chord_tests COMMAND pad_chord_tests)

    add_executable(frame_inspector_tests
        tests/ui/frame_inspector_test.cpp
    )
    target_include_directories(frame_inspector_tests PRIVATE
        "${LAVENDER_SHIFT_SDK_SOURCE_DIR}/include")
    add_test(NAME frame_inspector_tests COMMAND frame_inspector_tests)

    add_executable(loading_screen_aspect_tests
        tests/ui/loading_screen_aspect_test.cpp
    )
    target_link_libraries(loading_screen_aspect_tests PRIVATE rex::runtime)
    if(WIN32)
        add_custom_command(TARGET loading_screen_aspect_tests POST_BUILD
            COMMAND ${CMAKE_COMMAND}
                "-DSOURCE=$<TARGET_FILE:rex::runtime>"
                "-DDESTINATION=$<TARGET_FILE_DIR:loading_screen_aspect_tests>/$<TARGET_FILE_NAME:rex::runtime>"
                -P "${LAVENDER_SHIFT_STAGE_FILE_SCRIPT}"
            COMMENT "Staging rexruntime.dll beside loading_screen_aspect_tests"
            VERBATIM)
    endif()
    add_test(NAME loading_screen_aspect_tests COMMAND loading_screen_aspect_tests)

    add_executable(save_backups_tests
        tests/save/save_backups_test.cpp
        src/save_backups.cpp
    )
    target_include_directories(save_backups_tests PRIVATE src)
    target_link_libraries(save_backups_tests PRIVATE rex::runtime)
    if(WIN32)
        add_custom_command(TARGET save_backups_tests POST_BUILD
            COMMAND ${CMAKE_COMMAND}
                "-DSOURCE=$<TARGET_FILE:rex::runtime>"
                "-DDESTINATION=$<TARGET_FILE_DIR:save_backups_tests>/$<TARGET_FILE_NAME:rex::runtime>"
                -P "${LAVENDER_SHIFT_STAGE_FILE_SCRIPT}"
            COMMENT "Staging rexruntime.dll beside save_backups_tests"
            VERBATIM)
    endif()
    add_test(NAME save_backups_tests COMMAND save_backups_tests)

    add_executable(profile_body_tests
        tests/save/profile_body_test.cpp
        src/save/profile_body.cpp
    )
    target_include_directories(profile_body_tests PRIVATE src)
    add_test(NAME profile_body_tests COMMAND profile_body_tests)

    add_executable(camera_tuning_tests
        tests/camera_tuning_tests.cpp
    )
    target_include_directories(camera_tuning_tests PRIVATE src)
    add_test(NAME camera_tuning_tests COMMAND camera_tuning_tests)

    add_executable(cheats_rework_tests
        tests/cheats/cheats_rework_test.cpp
        src/cheats.cpp
        src/save/profile_body.cpp
    )
    target_include_directories(cheats_rework_tests PRIVATE src)
    target_link_libraries(cheats_rework_tests PRIVATE rex::runtime)
    if(WIN32)
        add_custom_command(TARGET cheats_rework_tests POST_BUILD
            COMMAND ${CMAKE_COMMAND}
                "-DSOURCE=$<TARGET_FILE:rex::runtime>"
                "-DDESTINATION=$<TARGET_FILE_DIR:cheats_rework_tests>/$<TARGET_FILE_NAME:rex::runtime>"
                -P "${LAVENDER_SHIFT_STAGE_FILE_SCRIPT}"
            COMMENT "Staging rexruntime.dll beside cheats_rework_tests"
            VERBATIM)
    endif()
    add_test(NAME cheats_rework_tests COMMAND cheats_rework_tests
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")

    add_executable(fh2_achievements_tests
        tests/achievements/fh2_achievements_test.cpp
        src/achievements/fh2_achievements.cpp
        src/achievements/achievement_progress.cpp
        src/achievements/achievement_strings.cpp
    )
    target_include_directories(fh2_achievements_tests PRIVATE src)
    target_link_libraries(fh2_achievements_tests PRIVATE rex::runtime)
    if(WIN32)
        add_custom_command(TARGET fh2_achievements_tests POST_BUILD
            COMMAND ${CMAKE_COMMAND}
                "-DSOURCE=$<TARGET_FILE:rex::runtime>"
                "-DDESTINATION=$<TARGET_FILE_DIR:fh2_achievements_tests>/$<TARGET_FILE_NAME:rex::runtime>"
                -P "${LAVENDER_SHIFT_STAGE_FILE_SCRIPT}"
            COMMENT "Staging rexruntime.dll beside fh2_achievements_tests"
            VERBATIM)
    endif()
    add_test(NAME fh2_achievements_tests COMMAND fh2_achievements_tests)

    add_executable(overlay_device_tests
        tests/mod/overlay_device_test.cpp
        src/mod/overlay_device.cpp
    )
    target_include_directories(overlay_device_tests PRIVATE src)
    target_link_libraries(overlay_device_tests PRIVATE rex::runtime)
    if(WIN32)
        add_custom_command(TARGET overlay_device_tests POST_BUILD
            COMMAND ${CMAKE_COMMAND}
                "-DSOURCE=$<TARGET_FILE:rex::runtime>"
                "-DDESTINATION=$<TARGET_FILE_DIR:overlay_device_tests>/$<TARGET_FILE_NAME:rex::runtime>"
                -P "${LAVENDER_SHIFT_STAGE_FILE_SCRIPT}"
            COMMENT "Staging rexruntime.dll beside overlay_device_tests"
            VERBATIM)
    endif()
    add_test(NAME overlay_device_tests COMMAND overlay_device_tests)

    add_executable(fh2_ui_api_tests
        tests/ui/fh2_ui_api_test.cpp
        src/ui/fh2_ui_api.cpp
        src/ui/ui_strings.cpp
    )
    target_include_directories(fh2_ui_api_tests PRIVATE src)
    target_compile_definitions(fh2_ui_api_tests PRIVATE
        LAVENDER_UI_STRINGS_NO_GUEST_HOOKS=1)
    add_test(NAME fh2_ui_api_tests COMMAND fh2_ui_api_tests)

    # These checks use assert; Release must execute them instead of compiling
    # away the test operations themselves.
    foreach(_lavender_test IN LISTS _lavender_test_targets)
        target_compile_options(${_lavender_test} PRIVATE
            $<IF:$<CXX_COMPILER_ID:MSVC>,/UNDEBUG,-UNDEBUG>)
    endforeach()

    add_custom_target(lavender_tests
        DEPENDS ${_lavender_test_targets}
    )
endif()
