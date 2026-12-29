# Changelog

All notable changes to Lavender Shift (Forza Horizon 2 Xbox 360 TU v2) are
documented in this file.

## Unreleased

- **Native ForzaTech renderer & audio promotion:**
  - Synced the native Vulkan 1.3 renderer bridge (`shift_forzatech_render.dll`)
    to Render ABI v30 with Next-Gen quality tier, strict retail zeroing,
    guest-authoritative lighting/world OIDs/car L4/VFX L5/HUD L6/world markers,
    and hot-path throttling + 32K readable-page cache.
  - Added the native FMOD audio bridge (`shift_forzatech_audio.dll`, Audio ABI
    v10) with L7 telemetry, stereo exhaust routing, CRadioSystem clock/song
    tracking, and Xenos PCM ring mixing.
  - Added the passive FH2 TU2 UI4 bridge (`ui4_texture_registry`,
    `ui4_command_recorder`, `ui4_passive_hooks`, `ui4_passive_ppc_hooks`) with
    DigitalGaugeTexture RTT preservation and Stage 4 UI4 latch/policy.
- **Diagnostics, parity harnesses & verification:**
  - Added live CPU profiler (`Shift+F3` overlay), frame profiler deltas, and
    playtest session recorder with overlay and bookmarks.
  - Added v2 visual/audio parity harnesses with negative controls, UI4
    multi-frame oracle (`tools/run-ui4-multiframe-oracle.py`), zero-Xenos
    lifecycle verifier (`tools/verify-zero-xenos-lifecycle.py`), and upgraded
    render-test runner (`tools/run-fh2-render-test.py`).
  - Added `LAVENDER_SHIFT_HOST_TESTS_ONLY` host test CI job with `-UNDEBUG`,
    retry-safe DLL staging (`cmake/LavenderStageFile.cmake`), and
    `stage_rexruntime` / cross-platform ForzaTech staging targets.
- **Build knobs, symbol codegen & CI validators (Wave 2):**
  - Ported build-time performance and verification knobs to `cmake/rexglue.cmake`
    and `CMakePresets.json`: `LAVENDER_SHIFT_CPU_BASELINE` (`sse4.1`/`fma`/`v3`),
    `LAVENDER_SHIFT_RECOMP_IPO`, `LAVENDER_SHIFT_RECOMP_PGO`
    (`OFF`/`GENERATE`/`USE`), `LAVENDER_SHIFT_RECOMP_ABI_POISON`,
    `LAVENDER_SHIFT_RECOMP_PROBE`, `LAVENDER_SHIFT_RECOMP_PLAIN_STACK`,
    `LAVENDER_SHIFT_RECOMP_FP_STRICT`, `LAVENDER_SHIFT_BOLT`, Windows
    `LINKER:/Brepro`, Linux `-z,max-page-size=0x200000`, explicit Release
    `-O3 -DNDEBUG`, `win-amd64-abipoison`, and `REXGLUE_OUTPUT_DIRECTORY`
    isolation.
  - Added the FH2 codegen warning gate (`config/accepted-codegen-warnings.json`,
    `tools/verify-codegen-log.py`, `tools/verify-codegen-log.ps1`).
  - Added verified TU2 image SHA-256 metadata to `config/fh2-symbols.toml` and
    deterministic symbol table codegen (`tools/generate-fh2-symbols.py` ->
    `src/mod/fh2_symbols.inc`, checked in CI).
  - Added `--game fh2` Zword RE wrappers (`tools/re/zword-mcp.py`,
    `tools/re/zword-workspace.py`) and CI validators for `docs/findings/*.toml`
    (`tools/check-findings.py`) and Markdown links
    (`tools/check-markdown-links.py`).
- **SDK alignment:** updated `thirdparty/shiftglue-sdk` and
  `config/release-toolchain.json` to ShiftGlue `ef074092`.

## 0.2.0 - 2026-11-18

- **macOS (Apple silicon):** added `tools/lavender_mac.py` setup and
  `LavenderShift-0.2.0-macos-arm64.tar.gz` archive flow ([MACOS.md](docs/MACOS.md)).
- **Frame generation & rendering:** added DISPLAY > FRAME GENERATION (FSR 3,
  DLSS, LSFG) with even FIFO pacing below display refresh, low-spec Windows
  shader translation optimizations, live MSAA/scale rebuild improvements, and
  shader replacement / reactive-mask groundwork.
- **Pinyon Shift parity:** completed live post-effect controls (bloom, motion
  blur with velocity-stencil fixup, depth of field), shadows and reflection
  updates, FOV, ultrawide aspect, HUD scale/safe zone, camera editor and
  immersive camera, audio mix and Your Music, host XAM dialogs, asset mods with
  archive integrity hooks, native CRT `pow`/LZX/FMOD output/ParamEQ, and 19
  specialized physics functions.

## 0.1.0 - 2026-11-11

- **Android from the launcher:** added prebuilt Android shell builds, automatic
  NDK/platform-tools doctor, bundled Turnip driver, USB install, and Wi-Fi
  sharing panel ([ANDROID.md](docs/ANDROID.md)).
- **Prebuilt toolchain assets:** added prebuilt ShiftGlue kit
  (`tools/build-shiftglue-kit.ps1`), trimmed LLVM repack
  (`tools/repack-toolchain.py`), and Microsoft library fetch via xwin.
- **Saves:** added profile save backups/restore and folder-based save sync
  ([SAVE_SYNC.md](docs/SAVE_SYNC.md)).

## 0.0.1 - 2026-11-10

- **Initial public release:** Stage 0 Windows Vulkan build for Forza Horizon 2
  (USA disc + title update v2) on ShiftGlue.
- **Launcher & setup:** WPF launcher, pinned toolchain provisioning, SHA-256
  disc/TU v2 verification, AOT shader pipeline builder, and portable `user\`
  state layout.
- **Gameplay & diagnostics:** live F6 settings menu, unified FRAME RATE
  control, vsync frame pacing, blocking ring-room wait, crash reporter, and
  stall watchdog.
