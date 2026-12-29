# Repository agent instructions — Lavender Shift (FH2 Xbox 360 TU2)

## Zero Guessing — 100% RE Source-of-Truth Only (MANDATORY)

Every renderer equation, shader constant, material flag, lighting/sky/fog/bloom/vignette/specular/headlight formula, HUD/minimap projection, audio parameter, physics curve, and guest memory offset MUST come **100% from verified retail Xbox 360 FH2 TU2 reverse-engineering evidence** — **guessing is strictly prohibited**.

- **NEVER eyeball screenshots to invent or tune magic shader multipliers**, fake ambient floors, heuristic substring material classifiers, guessed camera/minimap projections, or unverified struct/vtable offsets.
- **Xbox 360 FH2 TU2 (`4D530AA4`, USA disc `7C7779D1` + TU2 `0.0.2.12`) ONLY — ZERO Xbox One FH2 features:**
  - Sumo Digital's Xbox 360 *Forza Horizon 2* is a distinct ForzaTech 360 codebase derived from FH1.
  - **NEVER** import or fabricate Xbox One FH2 features: no dynamic rain/wetness/puddles/wipers, no Storm Island, no ANNA voice assistant, no Skill Songs, and no `TimeOfDayA`/`TimeOfDayB` weather blend (`sub_82688030` only evaluates `TimeOfDayA`).
  - Retail Xbox 360 FH2 radio has **3 player stations** (`Radio1` Horizon Pulse, `Radio2` Horizon Bass Arena, `Radio3` Horizon XS), **`Radio4_Silent` (`off_index == 3`)**, and **5 active 3D world/homespace PA feeds** (`Radio5_3d_PreRace`..`Radio9_3d_Streetrace`, indices `4..8`).
  - Authentic Xbox 360 FH2 showcase actors are Air Display Team jets (`Showcase_DisplayTeam`) and Fighter Jet — never fabricate synthetic FH1 helicopters/biplanes/P-51s.
- **Before changing any rendering, HUD, physics, or audio behavior**, establish ground truth from retail sources on disk:
  1. **Xenos `.fxobj` microcode + live `FH1FRM01` dumps:** inspect retail `.fxobj` shaders via `tools/re/fxobj-inspect.py` (`XenosRecomp.exe`) and capture live Xenos frame dumps (`fh1_frame_dump_frame`) inspected via `tools/re/inspect-fh1-pixel.py` to read exact `c0..c255` constants, render states, and bound textures.
  2. **FH2 TU2 Ghidra + generated TU2 PPC C++:** trace CPU-side constant packing, struct offsets, vtables, and game logic in `%LOCALAPPDATA%\PinyonRE\ghidra-fh2\fh2.gpr` (`tools/re/ghidra-mcp.py`) and `.local/generated/default/`.
  3. **Mounted retail Xbox 360 disc + TU2 bytes:** inspect `.rmb`, `.pgeo`, `.carbin` (`minor 0x11`), `.xml` (`Ribbon_00/TimeOfDay.xml`, `PostProcessingZones_Safe.xml`, `RadioSystem.xml`), `.xds`, `.bix`, `947_HUD`, and `gamedb.slt` directly from `.local/game/{disc,update}/`.
- **Clean-room boundary:** Write only our own independent analysis and code; never commit disassembly listings, decompiled code, or retail game bytes (`docs/LEGAL.md`).

## Guest-Authoritative Single-Subsystem Operating Model (MANDATORY)

- **Single Authority Rule:** The running Xbox 360 FH2 TU2 PowerPC engine is authoritative for **what exists, where it is, how it animates, which LOD/pass/OID/material it uses, and when it is visible**. `shift-engine` (`shift_forzatech_render.dll` ABI v30 + `shift_forzatech_audio.dll` ABI v10) owns high-resolution Vulkan residency, spec-exact retail asset decoding, `.fxobj`-family shading, and 4K/144fps GPU execution — never a second independently-simulated world fighting the guest. Keep `lavender_native_scene_cull = false` and guest render-prep/scene-walk hooks alive until Layer-1/4 structural visibility equivalence is proven.
- **Zero Silent Fallbacks:** Never ship silent texture substitutions, dropped `.bundle` slots, unverified FH1-leftover offsets, statistical UV guessing, or fabricated fallback actors. `placeholder_white_draws == 0` and `layer_fallback_draws == 0` are hard Layer-2 verification failures.
- **One Vertical Slice at a Time:** Follow: **Repro fixture -> Trace TU2 producer/consumer -> Failing 5-layer structural test (+ negative control) -> Smallest authoritative implementation -> Verify Scene/Submission/GPU/Motion + Lifecycle transitions -> Retire competing heuristic code -> Permanent regression test.**
- **5-Layer Structural Xenos Oracle + Mandatory Negative Controls:** Verify top-down (**L1 Scene Graph -> L2 `.fxobj` & Binding Census -> L3 Live Constant Bank `c0..c255` -> L4 Reverse-Z Depth + Object-Masked Visual Output -> L5 Temporal Lifecycle**) using Paired Parity Bundles (`tools/re/runtime-parity-analyzer.py`). Every verification gate MUST include a **negative control** (`NC1-NC6`) proving the gate fails and names the defect when an object, binding, constant, or transform is broken. Coarse `global_parity_loss` is a smoke guard only — never optimize it at the expense of any individual frame or subsystem.

## Target Platform & Native Renderer Contract

- **Xbox 360 FH2 TU2 (`default.xex` + `default.xexp`, `SpeechFacade`, `XMediaFacade`)** is the single required target.
- **Native ForzaTech (`shift_forzatech_render.dll` ABI v30 + `shift_forzatech_audio.dll` ABI v10)** uses the unified `shiftglue-sdk` (`shift-native-unified`). After rebuilding `shift-engine` DLLs, always stage fresh copies into `out/build/<preset>/` before testing `lavender_shift.exe`.
- Run `ctest --test-dir out/build/win-amd64-release --output-on-failure` after host changes.

## Save Safety & `.local/` Hygiene

- **NEVER** move, delete, reset, or overwrite live user saves or read-only pinned render seeds under `.local/render-seeds/*`.
- Scripted render tests (`tools/run-fh2-render-test.py`, `tools/run-global-parity.py`) MUST run from read-only pinned seeds copied into private per-run directories.
- Reuse a single scratch root (`.local/parity-work/`) for iterative parity captures and never leave sprawling multi-GB scratch runs in `.local/`. Never recursively delete NTFS junctions.

## Recording Verified TU2 Symbols & Commit Messages

- Record every verified Xbox 360 FH2 TU2 guest address, vtable, and struct offset in `config/fh2-symbols.toml` (and keep `tests/config/fh2_symbols_test.cpp` passing).
- Use Conventional Commits (`<type>(optional-scope): <imperative lowercase summary <= 72 chars>`, no trailing period, `Tests: <commands/result>` in body when validation ran, no AI assistant attribution trailers).
