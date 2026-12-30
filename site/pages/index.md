---
title: Overview
section: Start
order: 1
description: Documentation for Lavender Shift, the Xbox 360 release of Forza Horizon 2 (TU2) recompiled ahead of time to run natively on Windows and Android.
---

# Lavender Shift

The Xbox 360 release of *Forza Horizon 2* (Title Update v2, `0.0.2.12`), recompiled ahead of time into native code on [ShiftGlue](https://github.com/arcanite24/shiftglue-sdk) and rendered with the promoted **Native ForzaTech Vulkan 1.3** engine. Bring your own USA disc image and Title Update v2; the launcher verifies and builds everything locally.

{{release}}

Start with [Install](install.md), check the [Features](features.md) matrix, or configure the game in [Settings](settings.md). Developers can go straight to [Building from source](building.md), [Internals](internals.md), and the [Reverse engineering](game-rendering.md) records.

## Requirements

| | |
| --- | --- |
| Game | USA retail disc of *Forza Horizon 2* (`.iso`, title ID `4D530AA4`) plus **Title Update v2** (`0.0.2.12`, required) |
| System | Windows 10 or 11 (x64); Android 13+ (arm64, built from the PC launcher); Linux and Apple Silicon source builds |
| GPU | Vulkan 1.3 capable GPU |
| CPU | x86-64 with SSE4.1 (2013 or newer) or arm64 on Android |
| Disk | About 20 GB free on PC (about 9 GB on Android) |

## Status

| Area | State |
| --- | --- |
| Code | Ahead-of-time PowerPC-to-C++ translation on ShiftGlue with guest-native replacements for hot math, LZX, FMOD DSP, audio/UI update, car physics, and retired `.text` pages |
| Renderer | Promoted **Native ForzaTech Vulkan 1.3** (ABI v30, Stage 4) with Retail Pure defaults, Zero-Xenos UI4 bridge, warm `VkPipelineCache`, and native WMV9 FMV; Xenos retained for `--lavender_native_renderer=xenos` bisecting and lockstep compare (`1..5`, <kbd>F12</kbd>) |
| Audio | **Native ForzaTech Audio** (ABI v10) with live sound mix, custom music playback, and FH2 notification cues |
| Frame rate | 60 or 120 fps at accurate simulation speed, with unified F6 upscalers (Native TAA, CAS, FSR 1/2/3, DLSS, XeSS) and FSR 3 frame generation |
| In game | Settings on <kbd>F6</kbd>, unified live cheats (<kbd>F7</kbd> / <kbd>F10</kbd>), 46 achievements (1000G), PNG photos, save backups, and cross-device save sync |
| Modding | Native C Mod ABI v1 (`include/lavender_mod.h`), `ui_strings` slack overrides, `patches.toml` XML edits, `game/` VFS overlay, textures, and shader overrides |

## What is in the repository

The launcher, host bridge, native renderer/audio bindings, mod host, build scripts, and reverse-engineering analysis. It does **not** contain retail game files, assets, generated translations, or retail disc bytes. See [docs/LEGAL.md](https://github.com/arcanite24/lavender-shift/blob/main/docs/LEGAL.md).

## Getting help

- Common problems and bisecting: [Troubleshooting](troubleshooting.md).
- Bug reports: open an issue on [GitHub](https://github.com/arcanite24/lavender-shift/issues) with the launcher log or session diagnostics attached.
