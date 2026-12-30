---
title: Building from source
section: Technical
order: 1
description: How to configure, compile, and test Lavender Shift from a git checkout with ShiftGlue SDK and Shift Engine native renderer/audio DLLs.
---

# Building from source

Lavender Shift uses CMake (`CMakePresets.json`), Ninja, and LLVM/Clang (C++23) alongside [ShiftGlue](https://github.com/arcanite24/shiftglue-sdk) and the sibling `shift-engine` repository for the Native ForzaTech Vulkan 1.3 renderer and FMOD audio DLLs.

## Prerequisites

- **Compiler & tools:** LLVM/Clang 20+, CMake 3.25+, Ninja, Python 3.12+, and Visual Studio Build Tools (Windows SDK + MSVC runtime on Windows).
- **Repositories:**
  - `lavender-shift` (with `thirdparty/shiftglue-sdk` submodule initialized)
  - Optional sibling `../shift-engine` checkout providing `libs/forzatech_render` and `libs/forzatech_audio`
- **Retail game data (local only):** your own *Forza Horizon 2* USA `.iso` and Title Update v2 (`0.0.2.12`) placed under `.local/` (gitignored).

## Configure and build

On Windows, use the preset and build helper:

```powershell
# 1. Build the sibling Native ForzaTech DLLs (if shift-engine is checked out)
..\shift-engine\tools\fast-build.ps1 -Target shift_forzatech_render -Jobs 10
..\shift-engine\tools\fast-build.ps1 -Target shift_forzatech_audio -Jobs 10

# 2. Configure and build Lavender Shift
cmake --preset win-amd64-release
cmake --build --preset win-amd64-release --target lavender_shift lavender_tests
```

When `../shift-engine` is present, CMake detects both `shift_forzatech_render.dll` and `shift_forzatech_audio.dll` automatically and stages them beside `lavender_shift.exe`.

## Running unit tests

Every host unit test is compiled with `-UNDEBUG` (or `/UNDEBUG` on MSVC) so `assert(...)` checks always execute in Release builds:

```powershell
ctest --test-dir out/build/win-amd64-release --output-on-failure
```

To build and run host unit tests without generated PPC code (as in CI), pass `-DLAVENDER_SHIFT_HOST_TESTS_ONLY=ON`.

## Regenerating the symbol table

Named FH2 TU2 symbols and offsets live in `config/fh2-symbols.toml`, and mid-assembly hooks live in `config/analysis/default.toml`. Run `tools/generate-fh2-symbols.py` to regenerate `src/mod/fh2_symbols.inc`, then run `fh2_symbols_tests`.

## Building the documentation site

Install the Python dependencies once and run `site/build.py`:

```powershell
python -m pip install -r site/requirements.txt
python site/build.py
```

`site/build.py` reads reverse-engineering records directly from `docs/findings/*.toml`, generates the address index and `symbols.json` from `src/mod/fh2_symbols.inc`, writes the static site into `site/_build`, and fails on any broken internal link or missing `#anchor`.

See [docs/BUILDING.md](https://github.com/arcanite24/lavender-shift/blob/main/docs/BUILDING.md) for platform-specific toolchains and codegen options.
