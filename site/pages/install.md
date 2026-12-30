---
title: Install
section: Start
order: 2
description: How to install Lavender Shift on Windows, deploy to Android from the PC launcher, update existing installations, and sync saves between devices.
---

# Install

Lavender Shift ships as a self-contained Windows launcher archive on [GitHub Releases](https://github.com/arcanite24/lavender-shift/releases/latest). You supply your own *Forza Horizon 2* (USA) Xbox 360 disc image (`.iso`) and Title Update v2 (`0.0.2.12`); setup verifies both locally and never uploads game data.

## Windows

1. Download `LavenderShift-<version>-windows-x64.zip` from the [latest release](https://github.com/arcanite24/lavender-shift/releases/latest).
2. Extract it to a short path such as `C:\Games\LavenderShift`.
3. Open `LavenderShiftLauncher.exe`.
4. Select your USA `.iso` and Title Update v2 package, then click **Set up**.
5. Wait for the local build and asset extraction to complete (15 to 60 minutes on the first run; if interrupted, click **Set up** again to resume).
6. Click **Play**. Press <kbd>F6</kbd> in game to open [Settings](settings.md).

On subsequent launches, opening `LavenderShiftLauncher.exe` starts the game directly. Hold <kbd>Shift</kbd> while launching to reopen the launcher UI (for updates, save sync, or Android transfer). You can also launch `source\out\build\win-amd64-release\lavender_shift.exe` directly.

Your saves, configuration, logs, photos, and backups live under the `user` directory next to the launcher. Custom colour-grading `.cube` files go in `user\luts`.

## Updating

Extract the new release archive into your existing Lavender Shift folder and run **Set up** again. Only changed components rebuild, and your `user` folder (saves, settings, and mods) is preserved.

## Android

Once Lavender Shift is set up on your PC, the launcher can build and transfer an Android APK for Vulkan 1.3 devices (Android 13+, 64-bit arm64, about 9 GB free storage).

1. Open the launcher (hold <kbd>Shift</kbd> when starting) and select **Android**.
2. Click **Build APK**. The first build takes 15 to 45 minutes and requires about 15 GB of workspace on the PC.
3. Transfer to your device using either:
   - **Share on Wi-Fi:** scan the QR code, install the APK, open Lavender Shift, and enter the pairing code displayed on your PC.
   - **Install over USB:** connect with USB debugging enabled and let the launcher install and push game assets.

See [docs/ANDROID.md](https://github.com/arcanite24/lavender-shift/blob/main/docs/ANDROID.md) for device notes and troubleshooting.

## Save sync between devices

Lavender Shift can share your save profile and achievements across PC and Android through any folder-sync tool (Syncthing, Dropbox, OneDrive).

- **PC:** open **Save sync** in the launcher and select your shared sync folder (or set `lavender_sync_folder` in `lavender_shift.toml`).
- **Android:** sync `Android/media/studio.deimos.lavendershift/sync` with that same folder.

If both devices progressed independently, the game prompts you to choose which save to keep under **F6 > PROFILE > SAVE SYNC**, backing up the other copy into **Save backups**. See [docs/SAVE_SYNC.md](https://github.com/arcanite24/lavender-shift/blob/main/docs/SAVE_SYNC.md).

## Linux and macOS

Linux (x86-64 / Steam Deck) and Apple Silicon macOS builds are available from source; see [Building from source](building.md) and [docs/MACOS.md](https://github.com/arcanite24/lavender-shift/blob/main/docs/MACOS.md).
