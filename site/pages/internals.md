---
title: Internals
section: Internals
order: 1
description: Architecture of Lavender Shift: ShiftGlue AOT PowerPC recompilation, Native ForzaTech Vulkan 1.3 renderer (ABI v30), Native ForzaTech Audio (ABI v10), Zero-Xenos UI4 bridge, host-native replacements, and Native C Mod ABI v1.
---

# Internals

Lavender Shift runs the Xbox 360 *Forza Horizon 2* Title Update v2 (`0.0.2.12`) executable natively by translating its PowerPC `.text` section ahead of time to C++ via [ShiftGlue](https://github.com/arcanite24/shiftglue-sdk), then bridging rendering, UI4, audio, and modding to host-native Vulkan 1.3 and FMOD engines.

## Ahead-of-time recompilation and guest retirement

- **Codegen:** `config/analysis/default.toml` drives ShiftGlue codegen with local `cr`/`ctr`/`xer`, direct calls bypassing thunks (except explicit `host_overridden_functions`), `.rodata` folding, and specialized physics functions (`register_locals_functions`, `fixed_fp_mode_functions`, `single_precision_functions`).
- **Host-native replacements:** `src/guest_native/` replaces hot guest subsystems directly on the host — CRT `pow`/`log`, LZX decompression, FMOD output/DSP/reverb/stereo, voice-chat tick, loading screen waits, render-idle waits, audio/UI update thunks, scene culling, and car dynamics (`0x82ED2A38`).
- **Code retirement:** `src/guest_native/retire_code.cpp` retires the `.text` virtual range (`0x823F0000`–`0x832F384C`, `0xF0384C` bytes, leaving `PAGELK` untouched) once translated and validated.

## Native ForzaTech Vulkan 1.3 renderer

The promoted primary 3D renderer lives in `shift-engine` (`shift_forzatech_render.dll`, **ABI v30**) and is driven by `src/native_renderer/forzatech_bridge/` under the **Guest-Authoritative Single-Subsystem Contract**:

- The running TU2 PowerPC engine remains authoritative for what exists, transforms, animations, LODs, render passes, materials, weather, and visibility.
- `shift_forzatech_render.dll` owns high-resolution Vulkan 1.3 residency, spec-exact retail asset decoding, `.fxobj`-family shading, warm `VkPipelineCache` reuse, native WMV9 FMV presentation, and unified upscaling/frame generation.
- Bypass Stage 4 elides Xenos PM4 submission for the main 3D scene while keeping Xenos available for `--lavender_native_renderer=xenos` bisecting and lockstep dual-capture comparison (`--lavender_native_renderer_compare=1..5`, <kbd>F12</kbd>).

## Zero-Xenos UI4 bridge

`src/native_renderer/ui4_bridge/` intercepts Anark UI4 rendering directly without spinning up a Xenos pass:

- `ui4_command_recorder.cpp` and `ui4_passive_hooks.cpp` capture UI4 fixed-function draw commands, viewports, transforms, and text calls.
- `ui4_texture_registry.cpp`, `ui4_livery_baker.cpp`, `ui4_profile_thumbnail.cpp`, and `ui4_thumbnail_writeback.cpp` bridge UI4 textures, baked car liveries, and garage thumbnails straight into Vulkan.
- `src/ui/hostui/` renders Lavender Shift's own settings, cheats, achievements, and XAM dialogs using FH2's vector fonts and safe-area layout.

## Native ForzaTech Audio bridge

`src/native_audio/forzatech_audio_bridge.cpp` connects to `shift_forzatech_audio.dll` (**ABI v10**) while synchronizing live mix controls, radio state, dynamics snapshots, and achievement notification cues (`UIInGame/Master/UI/Notification` / `HZ2_SFX_HUD_Notification_GenericOn_01` via `CAudioEngine::Update` at `0x82D3C080`).

## Modding and Native C Mod ABI

Lavender Shift supports both declarative asset/XML mods and compiled native C mods:

- **Native C Mod ABI v1 (`include/lavender_mod.h`):** mods export `rex_mod_abi_version()` and `rex_mod_create(const LavenderModApi*, LavenderMod*)`, gaining semantic symbol/offset lookup (`src/mod/fh2_symbols.inc`, FH2 TU2 `A9DEA6F1D1200AF8`), guest memory read/write, hook subscriptions (`LAVENDER_HOOK_FRAME_TICK` through `LAVENDER_HOOK_SAVE_AFTER_DECRYPT`), main-thread guest tasks (`enqueue_guest_task` / `call_guest`), host cvars, key binds, dialogs, HUD labels, menu actions, and string overrides.
- **`ui_strings` slack overrides (`src/ui/ui_strings.{h,cpp}`):** four verified FH2 TU2 hooks (`0x82E39EC0` load path, `0x82E35E14` chunk allocation sizing, `0x82E35E5C` verbatim payload override, and `0x82E39FCC` parsed chunk handle) allow mods to replace any `.str` LSB2 entry with text of arbitrary length by growing the verbatim allocation and appending longer UTF-16BE strings past the stock pool while advancing the `0xFFFF` sentinel.
- **VFS overlay & XML patches:** `src/mod/overlay_device.{h,cpp}` (and `src/mods/data_patches.{h,cpp}`) layer `patches.toml` edits and mod `game/` files over the disc without modifying retail files, while `src/mods/archive_checks.cpp` bypasses block SHA-256 and file-size checks strictly for overridden paths.
- **Clean-room templates:** `mods_src/samples/` provides starter templates for native C (`hello_telemetry`), asset-only (`english_strings`), SQLite tuning (`db_tuning`), and XML merge (`xml_merge`) mods.
