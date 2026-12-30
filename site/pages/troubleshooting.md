---
title: Troubleshooting
section: Project
order: 1
description: Common setup, graphics, renderer bisecting, mod, and save-recovery solutions for Lavender Shift.
---

# Troubleshooting

## Setup fails or disc does not match

- Confirm you are using the **USA** retail disc of *Forza Horizon 2* (title ID `4D530AA4`) and **Title Update v2** (`0.0.2.12`).
- Extract Lavender Shift to a short path (such as `C:\Games\LavenderShift`) and ensure at least 20 GB of free disk space.
- If setup stops mid-way, click **Set up** again to resume from the last completed step.

## Bisecting rendering or audio issues

Lavender Shift runs on the promoted **Native ForzaTech Vulkan 1.3** renderer (`Stage 4`) by default. To determine whether a visual issue is in the native renderer or the guest stream:

```powershell
# Compare native vs Xenos lockstep dual capture (press F12 to capture a pair)
.\lavender_shift.exe --lavender_native_renderer_compare=3

# Fall back to the Xenos renderer for bisecting
.\lavender_shift.exe --lavender_native_renderer=xenos
```

On desktop Vulkan builds, press <kbd>Ctrl</kbd>+<kbd>F8</kbd> (or pass `--fh1_frame_inspector=true`) to open the Frame Inspector, or check session events in `<user>/logs/<session>.jsonl`.

## Settings file errors or missing defaults

If `lavender_shift.toml` becomes malformed or has an unsupported schema, Lavender Shift backs it up automatically before repairing missing defaults, or reports the path so you can restore an earlier copy from `<user>/config/backups/`.

## Save recovery and backups

Automatic save backups run after saves and on exit (`lavender_save_backups = true`). Open **F6 > PROFILE > SAVE BACKUPS** to inspect or restore a snapshot from `<user>/backups/saves`.

If a gameplay mod or cheat caused an unwanted save state, note that non-visual mods (`shares_save = false`) automatically play in `<user>-modded`, leaving your primary `<user>` profile untouched.

## Mod failed to load

Check `<user>/logs/` for `mod.rejected` events:

- **Wrong ABI / game version:** native C mods must declare `abi = 1` and `game_version = "A9DEA6F1D1200AF8"` in `mod.toml`.
- **Missing library exports:** native libraries must export `rex_mod_abi_version` and `rex_mod_create` using `include/lavender_mod.h`.
- **Conflict or missing dependency:** review `requires` and `conflicts` in each enabled mod's `mod.toml`.

## Reporting a bug

Open an issue on [GitHub](https://github.com/arcanite24/lavender-shift/issues) and include:

1. Your OS, GPU model, driver version, and whether you ran the native renderer or `--lavender_native_renderer=xenos`.
2. The latest `<user>/logs/<session>.jsonl` and any crash dump from `<user>/crashes/`.
3. Exact steps to reproduce (location, event, active mods or cheats).
