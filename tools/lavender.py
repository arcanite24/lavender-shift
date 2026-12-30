#!/usr/bin/env python3
"""Lavender Shift command-line launcher for Windows, Linux and macOS.

`launch` does what tools/launch.ps1 does without PowerShell: it checks the
build and the extracted Forza Horizon 2 USA disc + title update v2 files,
prepares the state directory, prepares Vulkan ahead-of-time shaders when
needed, sets the environment the game reads, starts lavender_shift, and
reports how it exited:

  lavender.py launch [--state-root DIR] [--game-root DIR] [--update-root DIR]
                     [--build-directory DIR]
                     [--configuration Release|RelWithDebInfo]
                     [--hidden] [--skip-shader-preparation] [--json]
                     [--render-test-script FILE --render-test-output DIR]
                     [-- game arguments...]

With --json the result is one object: {"result": ..., "process_id",
"exit_code"}, where result is normal-exit, crash (with crash_id, bundle and
issue_url from tools/lavender_crash.py), graphics-unavailable,
config-unavailable (with config), saved-content-unavailable, or error (with
error and reason: not-built, game-files-missing, update-files-missing,
already-running, shaders-failed, timeout).

Other commands, each printing one JSON object with --json where supported:

  setup            extract the player's FH2 disc and TU2 package; lavender_setup.py
  shortcuts        add it to Steam and the desktop menu; lavender_steam.py
  dlc              import and manage owned FH2 DLC; lavender_dlc.py
  import-save      bring a save from another install or Xenia; lavender_saves.py
  crash-report     sanitized crash bundles; lavender_crash.py
  config           the launcher's runtime settings; lavender_config.py
  hardware         GPU, CPU and display, and a preset for them; lavender_hardware.py
  paths            install, state and build locations, folder checks; lavender_common.py
  prepare-shaders  Vulkan shader preparation; lavender_shaders.py
  radio            custom radio stations and host music; lavender_radio.py
  mods             list, switch, order, install and remove mods; lavender_mods.py
  android          build, install and run on Android; lavender_android.py
  mac              setup, build and run on Apple silicon macOS; lavender_mac.py
  deck             copy a Linux build to a Steam Deck; lavender_deck.py
"""

from __future__ import annotations

import argparse
import json
import os
import shutil
import signal
import subprocess
import sys
from datetime import datetime, timezone
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import lavender_android  # noqa: E402
import lavender_common  # noqa: E402
import lavender_config  # noqa: E402
import lavender_crash  # noqa: E402
import lavender_deck  # noqa: E402
import lavender_dlc  # noqa: E402
import lavender_hardware  # noqa: E402
import lavender_mac  # noqa: E402
import lavender_mods  # noqa: E402
import lavender_radio  # noqa: E402
import lavender_saves  # noqa: E402
import lavender_setup  # noqa: E402
import lavender_shaders  # noqa: E402
import lavender_steam  # noqa: E402

ROOT = lavender_common.ROOT
WINDOWS = lavender_common.WINDOWS
EXECUTABLE = lavender_common.EXECUTABLE
STATE_DIRECTORIES = ("cache", "config", "crashes", "logs", "reports", "user")
# Exits the game takes on purpose; a crash report would not help.
GAME_EXITS = {
    1306: "config-unavailable",
    1307: "saved-content-unavailable",
    1308: "graphics-unavailable",
}
# Windows ends a process whose window stopped answering with this code.
HUNG_WINDOW_EXIT = 0xCFFFFFFF - (1 << 32)


class LaunchError(RuntimeError):
    def __init__(self, message: str, reason: str = "error"):
        super().__init__(message)
        self.reason = reason


def default_build_directory(configuration: str) -> Path:
    return lavender_common.build_directory(configuration)


def game_running() -> bool:
    return lavender_common.game_running()


def powershell() -> str | None:
    return shutil.which("pwsh") or shutil.which("powershell")


def prepare_state(state: Path) -> None:
    for directory in ("",) + STATE_DIRECTORIES:
        (state / directory).mkdir(parents=True, exist_ok=True)
    pending = state / "reports" / "pending-report.json"
    if pending.is_file():
        pending.unlink()


def prepare_shaders(state: Path, game: Path, update: Path, build: Path,
                    as_json: bool = False) -> None:
    if WINDOWS:
        shell = powershell()
        prep_script = ROOT / "tools" / "prepare_shaders.ps1"
        if shell is not None and prep_script.is_file():
            command = [shell, "-NoProfile", "-File", str(prep_script),
                       "-UserRoot", str(state)]
            extractor = build / lavender_common.EXTRACTOR
            if extractor.is_file():
                command += ["-ArchiveExtractor", str(extractor)]
            if subprocess.run(command, stdout=subprocess.DEVNULL).returncode:
                raise LaunchError("could not prepare Vulkan shader storage", "shaders-failed")
            return
    try:
        lavender_shaders.prepare(state, game, build, as_json, update=update)
    except lavender_common.CommandError as error:
        raise LaunchError(str(error), "shaders-failed") from None


def crash_report(state: Path, executable: Path, started: datetime, pid: int,
                 exit_code: int) -> dict:
    """The sanitized bundle and issue link (tools/lavender_crash.py)."""
    try:
        return lavender_crash.create(state, executable, started, pid, exit_code)
    except (lavender_crash.CrashError, OSError, ValueError) as error:
        print(f"warning: the crash report could not be prepared: {error}", file=sys.stderr)
        return {}


def exit_result(exit_code: int) -> str | None:
    for code, result in GAME_EXITS.items():
        if exit_code == code or (not WINDOWS and exit_code == code & 0xFF):
            return result
    return None


def launch(args: argparse.Namespace) -> dict:
    game = lavender_common.game_root(args.game_root)
    update = lavender_common.update_root(args.update_root)
    state = lavender_common.state_root(args.state_root)
    build = (args.build_directory.resolve() if args.build_directory
             else default_build_directory(args.configuration).resolve())
    executable = build / EXECUTABLE
    if not executable.is_file():
        raise LaunchError(f"the game is not built at {build}", "not-built")
    if not (game / "default.xex").is_file():
        raise LaunchError(f"game files are missing at {game}", "game-files-missing")
    if not update.is_dir():
        raise LaunchError(f"title update v2 files are missing at {update}", "update-files-missing")
    if game_running():
        raise LaunchError("Lavender Shift is already running", "already-running")

    prepare_state(state)
    if not args.skip_shader_preparation and not args.render_test_script:
        prepare_shaders(state, game, update, build, args.json)

    # Matches tools/launch.ps1 and src/install_paths.cpp FH2 TU2 flags.
    arguments = [
        f"--game_data_root={game}",
        f"--update_data_root={update}",
        f"--user_data_root={state}",
        "--xex_apply_patches=true",
        "--gpu_backend=vulkan",
        "--xam_xstudio_request_unsupported=true",
        "--gpu_read_pointer_publish_dwords=1024",
    ] + list(args.game_arguments)

    environment = dict(os.environ)
    environment.update({
        "LAVENDER_SHIFT_STATE_ROOT": str(state),
        "LAVENDER_SHIFT_GAME_ROOT": str(game),
        "LAVENDER_SHIFT_UPDATE_ROOT": str(update),
        "REX_D3D12_ALLOW_VARIABLE_REFRESH_RATE_AND_TEARING": "false",
    })
    if args.hidden:
        environment["REX_WINDOW_HIDDEN"] = "1"
        arguments.append("--audio_mute=true")
    if args.render_test_script:
        script_path = str(args.render_test_script.resolve())
        environment["LAVENDER_SHIFT_FH2_RENDER_TEST_SCRIPT"] = script_path
        arguments.append(f"--fh2_render_test_script={script_path}")
        if args.render_test_output:
            output_path = str(args.render_test_output.resolve())
            environment["LAVENDER_SHIFT_FH2_RENDER_TEST_OUTPUT"] = output_path
            arguments.append(f"--fh2_render_test_output={output_path}")
        if not args.include_opening_movies:
            arguments.append("--lavender_skip_intro_movies=true")

    started = datetime.now(timezone.utc)
    if args.json:
        lavender_common.emit_event("play", 100, "Starting Lavender Shift.", True)
    process = subprocess.Popen([str(executable)] + arguments, cwd=str(build), env=environment)
    try:
        exit_code = process.wait(timeout=args.timeout)
    except subprocess.TimeoutExpired:
        process.kill()
        process.wait()
        raise LaunchError(f"timed out after {args.timeout} seconds", "timeout")
    if WINDOWS and exit_code >= 0x80000000:
        exit_code -= 1 << 32  # NTSTATUS
    result: dict = {
        "result": "normal-exit" if exit_code == 0 else "crash",
        "process_id": process.pid,
        "exit_code": exit_code,
    }
    if not WINDOWS and exit_code < 0:
        try:
            result["signal"] = signal.Signals(-exit_code).name
        except ValueError:
            pass
    special = exit_result(exit_code) if exit_code > 0 else None
    if special:
        result["result"] = special
        if special == "config-unavailable":
            result["config"] = str(state / "config" / lavender_config.CONFIG_NAME)
    elif WINDOWS and exit_code == HUNG_WINDOW_EXIT and \
            lavender_crash.closed_cleanly(state, process.pid, started):
        result["result"] = "normal-exit"
        result["closed_unresponsive"] = True
    elif exit_code:
        report = crash_report(state, executable, started, process.pid, exit_code)
        for key in ("crash_id", "bundle", "issue_url", "graphics_driver", "graphics_memory",
                    "disc_read_error", "missing_file"):
            if key in report:
                result[key] = report[key]
    return result


def _dispatch_legacy_cli(module, forwarded: list[str]) -> int:
    """Dispatches to an existing standalone CLI module (lavender_setup.py,
    lavender_android.py, lavender_mac.py) that parses sys.argv in main()."""
    cleaned = forwarded[1:] if forwarded and forwarded[0] == "--" else list(forwarded)
    previous = sys.argv
    sys.argv = [str(Path(module.__file__).resolve()), *cleaned]
    try:
        code = module.main()
        return int(code) if isinstance(code, int) else 0
    except SystemExit as exc:
        if exc.code is None:
            return 0
        return int(exc.code) if isinstance(exc.code, int) else 1
    finally:
        sys.argv = previous


def _dispatch_crash_report(args: argparse.Namespace) -> int:
    """Dispatches to lavender_crash.run(args) using lavender_crash's contract."""
    try:
        result = lavender_crash.run(args)
        if args.json:
            print(json.dumps(result, separators=(",", ":")))
        else:
            print(json.dumps(result, indent=2))
        return 0
    except (lavender_crash.CrashError, OSError, ValueError) as error:
        if getattr(args, "json", False):
            print(json.dumps({"error": str(error)}, separators=(",", ":")))
        else:
            print(f"error: {error}", file=sys.stderr)
        return 1


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    commands = parser.add_subparsers(dest="command", required=True)

    start = commands.add_parser("launch", help="start Lavender Shift")
    start.add_argument("--configuration", choices=("Release", "RelWithDebInfo"),
                       default="Release")
    start.add_argument("--build-directory", type=Path)
    start.add_argument("--game-root", type=Path)
    start.add_argument("--update-root", type=Path)
    start.add_argument("--state-root", type=Path)
    start.add_argument("--hidden", action="store_true", help="no window, audio muted")
    start.add_argument("--skip-shader-preparation", action="store_true")
    start.add_argument("--render-test-script", type=Path)
    start.add_argument("--render-test-output", type=Path)
    start.add_argument("--include-opening-movies", action="store_true",
                       help="play the opening movies in a render test")
    start.add_argument("--timeout", type=float, help="seconds before the game is stopped")
    start.add_argument("--json", action="store_true", help="print the result as JSON")
    start.add_argument("game_arguments", nargs="*", help="after --, passed to the game")

    for module in (
        lavender_common,
        lavender_config,
        lavender_crash,
        lavender_deck,
        lavender_dlc,
        lavender_hardware,
        lavender_mods,
        lavender_radio,
        lavender_saves,
        lavender_shaders,
        lavender_steam,
    ):
        module.add_parser(commands)

    for name, help_text in (
        ("setup", "extract the FH2 USA disc and title update v2 (lavender_setup.py)"),
        ("android", "build, install and run on Android (lavender_android.py)"),
        ("mac", "setup, build and run on Apple silicon macOS (lavender_mac.py)"),
    ):
        forwarded = commands.add_parser(name, help=help_text, add_help=False)
        forwarded.add_argument("forwarded_args", nargs=argparse.REMAINDER)

    return parser


def main(argv: list[str] | None = None) -> int:
    raw = list(sys.argv[1:] if argv is None else argv)
    legacy = {
        "setup": lavender_setup,
        "android": lavender_android,
        "mac": lavender_mac,
    }
    if raw and raw[0] in legacy:
        return _dispatch_legacy_cli(legacy[raw[0]], raw[1:])

    parser = build_parser()
    args = parser.parse_args(raw)

    if args.command == "crash-report":
        return _dispatch_crash_report(args)

    modules = {
        "config": lavender_config,
        "deck": lavender_deck,
        "dlc": lavender_dlc,
        "hardware": lavender_hardware,
        "import-save": lavender_saves,
        "mods": lavender_mods,
        "paths": lavender_common,
        "prepare-shaders": lavender_shaders,
        "radio": lavender_radio,
        "shortcuts": lavender_steam,
    }
    if args.command in modules:
        return modules[args.command].main(args)

    try:
        result = launch(args)
    except LaunchError as error:
        if args.json:
            print(json.dumps({"result": "error", "reason": error.reason, "error": str(error)}))
        print(f"error: {error}", file=sys.stderr)
        return 1
    print(json.dumps(result) if args.json else "\n".join(f"{k}: {v}" for k, v in result.items()))
    return 0 if result["result"] == "normal-exit" else 1


if __name__ == "__main__":
    sys.exit(main())
