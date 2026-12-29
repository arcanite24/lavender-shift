# Public release backlog (RL-*)

Goal: a player with a Windows PC, their own Forza Horizon 2 USA disc image
and the title update v2 package downloads one archive, runs the launcher,
and plays. Nothing from the game is distributed. The model is Pinyon
Shift's (its `docs/INSTALLING.md`): the archive holds the launcher and
this repository's source; the launcher fetches pinned build tools and
ShiftGlue, extracts the player's files, generates the translation and
compiles the game on the player's machine.

Scope and release history: `0.0.1` shipped Windows 10 2004+ x64 (Vulkan,
Stage 0). `0.1.0` added prebuilt ShiftGlue kits, trimmed LLVM repacks,
and Android APK builds from the Windows launcher ([ANDROID.md](ANDROID.md)).
`0.2.0` added `LavenderShift-<version>-macos-arm64.tar.gz` for Apple
silicon, set up from Terminal with `tools/lavender_mac.py setup`
([MACOS.md](MACOS.md)); a Mac launcher window is not planned yet. Current
`main` promotes **Native ForzaTech** (Vulkan 1.3 Render ABI v30 + FMOD
Audio ABI v10 + passive FH2 TU2 UI4 bridge) alongside Wave 0/1/2 CI,
diagnostics, build-knob, symbol-codegen, and parity-oracle tooling
([CHANGELOG.md](../CHANGELOG.md)).

## What Pinyon already has and Lavender reuses

| Piece | Pinyon | Lavender |
| --- | --- | --- |
| Pinned tools | `config/release-toolchain.json`, `tools/provision-toolchain.ps1` | same pins, Lavender's own copy |
| Shared script helpers | `tools/release-common.ps1` (downloads with SHA-256, events, local paths) | trimmed copy |
| Setup | `tools/setup-preview.ps1`: verify, extract, codegen, build, JSON events | `tools/setup-release.ps1` around `lavender_setup.py` and `build.ps1` |
| Launch | `tools/launch-preview.ps1` with a state root | `tools/launch.ps1 -UserRoot` |
| Launcher | WPF (`launcher/PinyonShift.Launcher`), 2.8k lines of window code | a new, small WPF window with Pinyon's payload extractor; Android panel and Wi-Fi share from 0.1.0 (RL-11); no wheel, DLC, radio |
| Packaging | `tools/package-launcher.ps1/.py`, `release.yml` | `tools/package-release.ps1`; the Android shell from 0.1.0 (RL-11) |

## Items

| ID | Item | Done when | Status |
| --- | --- | --- | --- |
| RL-1 | **Release toolchain**: `config/release-toolchain.json` (CMake, Ninja, LLVM, Python, MinGit, Build Tools, ShiftGlue pin) and `tools/provision-toolchain.ps1` | a fresh folder provisions every tool from pinned, hashed downloads; `build.ps1` reads the manifest instead of fixed folder names | done: a fresh folder (`D:\lavender-rl-test`, no `.local`) provisions every tool under Windows PowerShell 5.1; `build.ps1` reads the manifest |
| RL-2 | **Setup script**: `tools/setup-release.ps1 -IsoPath -UpdatePath -JsonEvents`, checks Windows, disk space, running game; disc and update verify; extract; generator; codegen; build; `setup-error.json` on failure | a source archive plus the two player files reach a built exe with no checkout and no Pinyon toolchain | done 2026-11-10: from a source copy with no `.local` to a built exe, AOT pipelines and `setup-state.json` on multivac (generator 1.5 min, codegen 2.3 min, game 5.4 min; tools and extraction a few minutes more) |
| RL-3 | **State root**: saves, config and logs under one player folder (`%LOCALAPPDATA%\LavenderShift\...` or portable `data\`), passed to the game | launch from the launcher and from `launch.ps1` share one save | done: portable layout, `user\` beside the launcher (see Decisions); `launch.ps1 -UserRoot` and the launcher use the same folder |
| RL-4 | **Launcher**: WPF, Lavender branding; first-run screen (choose disc image and title update, install folder, progress per stage, failure report); play screen (Play, settings that exist in the game's own menu stay there, open logs and saves folders, check for updates) | setup and play work from the packaged archive on multivac and on blindvac | first version works on multivac from the packaged ZIP: setup driven through the window, the failure screen (unpushed ShiftGlue pin), retry, Play and back to Ready; no update check yet; blindvac run is RL-8 |
| RL-5 | **Packaging**: `tools/package-launcher.ps1` builds `LavenderShift-Launcher.zip` with the launcher, a source payload (git archive of the tag plus the ShiftGlue pin) and SHA-256 | the zip installs and plays on a machine that never had the repository | done on multivac: `tools/package-release.ps1` makes `LavenderShift-0.1.0-windows-x64.zip` (63.5 MB, 125 source files); installs and plays from `D:\lavender-pkg-test` |
| RL-6 | **Repository readiness**: README for players, `docs/LEGAL.md`, LICENSE, THIRD_PARTY_NOTICES, CONTRIBUTING, SECURITY, issue templates; audit that no game data, disassembly or keys are tracked | an audit script finds nothing; the docs say what a player needs | done 2026-11-10: LICENSE (BSD 3-Clause), `docs/LEGAL.md`, `THIRD_PARTY_NOTICES.md`, CONTRIBUTING, SECURITY, the problem-report issue template; `tools/check-repository-boundary.ps1` passes and the full history holds no game-type or large blobs, keys or tokens |
| RL-7 | **CI and release workflow**: build check on push; tag `v*` builds the launcher zip and drafts a release with notes and the hash | a test tag produces a draft release | done 2026-11-10: CI green on `main`; tag `v0.0.1` built the kit (13.7 min on the runner) and the LLVM repack (same SHA-256 as a local repack) and drafted the release with the launcher ZIP and both assets pinned in its payload |
| RL-10 | **Prebuilt pieces** (Pinyon Shift's TP-1 to TP-4): a trimmed LLVM (`tools/repack-toolchain.py`), the ShiftGlue kit (`tools/build-shiftglue-kit.ps1`: generator, runtime and GPU DLLs, CMake package, C++ runtime, built with the game's x86-64-v3 flags), pinned in the payload by `tools/apply-prebuilt-pins.py` from `package-release.ps1 -PrebuiltAssets`; with the kit, the launcher's Microsoft license box lets xwin fetch the C++ libraries and Windows SDK in place of the Build Tools | a packaged install with the pins sets up without Git, a ShiftGlue build or the Build Tools, and plays | done 2026-11-10 on multivac (`D:\lavender-tp-test`, assets from a local folder, license accepted): whole setup 6.1 min (was about 12 min from source), codegen 103 s, game configure 10 s and build 110 s (was 5.4 min with the SDK sub-build), no generator build; reaches the title screen. Kit 24 MB (built in 4 min), LLVM repack 89 MB (253 MB unpacked), sysroot 786 MB from Microsoft. Pinyon's kit can't be reused: other ShiftGlue revision and CPU baseline. Host objects not ported (one host file reads generated headers). The workflow publishes the kit only when `LAVENDER_SHIFT_PUBLISH_WINDOWS_KIT` is set (NGX loader, docs/LEGAL.md) |
| RL-11 | **Android from the launcher** (0.1.0, after Pinyon Shift's TP-5 and its Android panel): the release's prebuilt Android shell (`lavender_android.py shell`, the `prebuilt-android` job), `doctor --install` downloading the pinned NDK and platform-tools without a JDK, the bundled Turnip driver from its pinned release, the launcher's Android panel (`MainWindow.Android.cs`: Build APK, Share on Wi-Fi, Install over USB, Save a copy) and the app's setup screen (`SetupActivity`) receiving the share | a player's install builds the package with only the NDK, and the package installs and plays from both install paths | done 2026-11-11 on multivac and the Odin 2 Portal, with the shell pinned from a local file and no Android SDK, JDK or Git on the PATH: shell built in 5.8 min (43 MB), doctor fetched NDK r29 and platform-tools in 35 s, the player build compiled 143 steps (the game's code only) in 8 min, 48 MB package with Turnip; USB install and push-data, the icon routes through the setup screen to the game, Turnip loads from the package, gameplay 17 s after start; the share paired and copied over adb reverse. Not tested: UDP discovery and the Windows firewall prompt on a real Wi-Fi share, a full 7 GB copy over Wi-Fi, the APK download page on a device, the CI job itself (a dry run of the workflow covers it) |
| RL-8 | **Release candidate**: clean-machine run (blindvac, a fresh Windows user), a 30-minute play session, known issues written down | the user approves publishing | blindvac run 2026-11-10 (i5-8250U, UHD 620, no Visual Studio, Git or .NET): setup from the release ZIP through the launcher in 16.7 min with the prebuilt kit and fetched Microsoft libraries, 9.9 GB installed, title and opening drive reached with the keyboard after three fixes below; 30-minute session and approval open |
| RL-9 | **Publish**: create the public GitHub repository, push, publish releases | user's call; nothing is published before it | repository public at github.com/arcanite24/lavender-shift since 2026-11-10; `v0.0.1`, `v0.1.0`, and `v0.2.0` tagged; next release will ship Native ForzaTech (ABI v30/v10), Wave 0/1/2 CI/build/symbol/parity tooling, and `CHANGELOG.md` |
| RL-12 | **Native ForzaTech & Wave 0/1/2 readiness**: Render ABI v30 + Audio ABI v10 bridge, passive UI4 + DigitalGauge RTT, CI host tests (`LAVENDER_SHIFT_HOST_TESTS_ONLY`), retry DLL staging, live CPU profiler, session recorder, parity harnesses (visual, audio, UI4 oracle, zero-Xenos), build knobs (`sse4.1`/`fma`/`v3`, IPO/PGO/BOLT, ABI poison/probe), codegen warning gate, FH2 symbol codegen (`src/mod/fh2_symbols.inc`), and findings/markdown CI gates | CI checks + host tests + parity harnesses green | in progress on `main`: Wave 0 and Wave 1 landed; Wave 2 build/symbol/validator/docs/tooling landing now |

## Decisions taken

- WPF launcher first: the Windows-only release does not need Avalonia;
  Pinyon's Desktop (Avalonia) launcher is the template when Linux comes.
- The player provides both the disc image and the title update; the
  launcher checks them against the supported hashes before extracting.
- Settings live in the game's F6 menu; the launcher keeps only what must
  be set before start (none yet).
- Portable install (RL-3): everything lives under the folder the release
  ZIP was extracted to. `source\` holds the unpacked payload, toolchain,
  extracted game files and build; `user\` holds saves, settings, cache and
  game logs; `launcher.json` remembers the chosen files. The source folder
  keeps its name across releases, so an update extracts over it (removing
  files the old payload listed and the new one drops), rebuilds only what
  changed and keeps the extracted disc. Run from a checkout, the launcher
  uses the checkout and `.local\user`.
- The disc and update are checked against the supported module hashes
  (`SUPPORTED_DISC_MODULES`, `SUPPORTED_UPDATE_PATCHES` in
  `tools/lavender_setup.py`) before anything is written.
- Progress: setup emits `::lavender::{stage, percent, message}` lines;
  the two Ninja builds report their `[done/total]` counter, so the bar
  moves during the hour-long first build.

## Before publishing

- Done 2026-11-10: ShiftGlue main pushed (pin 1b009e88), repository
  public, CI green, `v0.0.1` drafted with the kit and LLVM. The draft's
  launcher ZIP, with its assets seeded from the draft (draft assets need a
  login until published), set up through the launcher in 5.4 min on
  multivac and reached the title screen.
- Publishing the draft makes the asset URLs public; setup downloads them
  from there.
- The ShiftGlue kit links NVIDIA's static NGX loader; the maintainer
  confirmed on 2026-11-10 that NVIDIA's approval covers publishing it.
  The repository variable `LAVENDER_SHIFT_PUBLISH_WINDOWS_KIT=true`
  turns it on; without it a release ships the trimmed LLVM only.

## Problems the packaged test found (fixed)

- blindvac: the disk check reserved room for the Build Tools even when
  setup fetches the Microsoft libraries, and its hint named a launcher
  option Lavender does not have. It now asks for 20 GB.
- blindvac: xwin and the kit's `rexglue.exe` exited with 0xC0000135 on a
  PC without the Visual C++ runtime. Setup copies the kit's `redist`
  DLLs beside both.
- blindvac: with no controller, Return did nothing at the title. New
  configs now turn on `mnk_mode`, as Pinyon Shift does.
- Started from a PowerShell 7 prompt, the launcher handed Windows
  PowerShell 7's `PSModulePath`, and setup failed with "Get-FileHash is
  not recognized". The launcher now removes the variable for setup.
- Windows PowerShell 5.1 turned a CMake warning on stderr into a
  terminating error; `build.ps1` now judges native commands by exit code.
- A failed ShiftGlue fetch left an empty `--no-checkout` clone that the
  next setup refused as "local changes". A `.local\rexglue.prepared`
  marker now tells a finished checkout from an interrupted one.
