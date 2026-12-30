---
title: Settings
section: Playing
order: 1
description: In-game settings menu (F6), graphics and upscaler controls, HDR, audio mix, camera editor, live cheats (F7/F10), achievements, saves, and host cvars.
---

# Settings

Press <kbd>F6</kbd> in game (or choose **PC SETTINGS** on the pause menu's Home tile) to open the host settings menu. All changes are saved atomically to `<user>/config/lavender_shift.toml` with automatic backups in `<user>/config/backups/`.

## Graphics and upscaling

Lavender Shift runs on the promoted **Native ForzaTech Vulkan 1.3** renderer (`Stage 4`, ABI v30) by default, using Retail Pure defaults and automatic `HardwareProfile` GPU tier detection.

Under **F6 > GRAPHICS**:

- **Resolution scale:** 1x (`1280 × 720`) through 4x (`5120 × 2880`).
- **Frame rate:** 30, 60, or 120 fps (`host_present_fps_limit`) with accurate simulation speed and host-paced crowd/camera animations.
- **Upscaling & anti-aliasing:** unified controls for Native TAA, CAS, FSR 1, FSR 2, FSR 3, NVIDIA DLSS (Windows RTX), and Intel XeSS, plus FSR 3 frame generation (`present_frame_generation`).
- **Post effects:** per-frame bloom scale (`0`–`200%`), live motion blur strength (`0`–`200%`), depth-of-field toggle, shadow toggle (`SkipShadowMapUnlessCockpit`), reflection update rate (`EnvMapFrequencyScale`), and custom `.cube` colour LUTs from `<user>/luts`.
- **Renderer override:** pass `--lavender_native_renderer=xenos` to bisect against the Xenos fallback or `--lavender_native_renderer_compare=1..5` (<kbd>F12</kbd>) for lockstep dual capture.

## Display and HDR

- **Display mode & VSync:** windowed, borderless, or fullscreen (`display_mode`, `vsync`, `present_vsync_mode`).
- **Ultrawide (Hor+):** `lavender_hor_plus = true` widens the horizontal field of view to match the window aspect ratio while preserving the 16:9 HUD shape.
- **HDR:** `lavender_windows_hdr = true` enables Windows display HDR while Lavender Shift is running and restores SDR automatically on exit.

## Controls and input

- **Controllers:** XInput and SDL gamepads with custom button mappings (`gamecontrollerdb.txt` + `config/gamecontrollerdb-extra.txt`), plus DualSense adaptive triggers (`pad_ds_triggers`) and lightbar (`pad_ds_lightbar`).
- **Keyboard & mouse:** enabled alongside controllers (`mnk_mode = true`) with driving-first defaults rebindable under **F6 > CONTROLS**.
- **Touch controls:** on-screen touch pad on Android.

## Audio mix

Under **F6 > AUDIO**, the Native ForzaTech Audio bridge (ABI v10) exposes live volume sliders for master, engine, other cars, tyres, wind, ambience, and music, plus compressor/saturator toggles and custom music playback (next/previous track binds).

## Camera and gameplay

- **Camera editor:** live chase camera height, distance, vertical FOV scale, and stiffness.
- **Immersive camera:** built-in G-force, corner lean, speed shake, and head sway layers applied over the camera archive.
- **Head tracking:** OpenTrack UDP receiver for cockpit and hood cameras.
- **Developer launch options:** live toggles for skippable voice-overs (`allowskipvoiceover`), disabling automatic resets (`NoHandOfGodReset`), skipping attract videos (`noattractvideo`), and photo mode camera collision (`disablephotomodecollisiondetection`).
- **AI opponents:** optional removal of trailing AI catch-up (`lavender_cheat_no_catch_up`) and unrestricted event car eligibility (`lavender_cheat_any_car_events`).

## Cheats

Press <kbd>F7</kbd> or <kbd>F10</kbd> to open the unified live Cheats menu (hot-reloadable without restarting; automatic save backups protect your profile before mutations):

- **Economy & progression:** set or add credits, add fame/popularity, set wristband level (`1` Yellow through `5` Gold), boost or lock endless skill chains.
- **Vehicle:** repair & wash, no damage, always clean, forward speed boost, instant stop, flip/unstick, freeze player car, freeze AI cars.
- **World & exploration:** fast travel anywhere on the map, reveal all activities / Treasure Map, token unlocks, free camera, hold or scale time of day, and HUD visibility toggle.

## Achievements and saves

- **Achievements:** 46 achievements totaling 1000G (37 offline-unlockable for 750G, 5 wristbands) with progress tracking, an optional HUD tracker chip, and unlock toasts accompanied by FH2's native `HZ2_SFX_HUD_Notification_GenericOn_01` notification sound.
- **Save backups:** `lavender_save_backups = true` snapshots your profile under `<user>/backups/saves` after saves and on exit (keeping `lavender_save_backup_count` copies, default `10`) and restores them from **F6 > PROFILE**.
- **Forza Data Out telemetry:** UDP telemetry stream for external dashboards and motion rigs.
- **Mods:** set `enabled_mods = "mod_a, mod_b"` (earlier wins). Visual/audio mods with `shares_save = true` keep your main save; gameplay/database mods automatically isolate into `<user>-modded`.
