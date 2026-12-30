#!/usr/bin/env python3
"""Vulkan shader preparation for Lavender Shift (Forza Horizon 2 TU2).

Vulkan translates shaders and creates pipelines as the game runs, and keeps
them for later launches: its shader and pipeline storage, the Vulkan pipeline
cache and the driver's own shader cache. Free roam's pipelines come from a
catalog of earlier play (config/aot-pipelines.json): its shaders are rebuilt
from the player's own disc, title update v2, and installed DLC and written to
4D530AA4.fbo.aot.xpso, which the game builds behind the title or ahead of time
with --lavender_precompile_aot_shaders=true.

  lavender.py prepare-shaders [--state-root DIR] [--game-root DIR]
                              [--update-root DIR] [--build-directory DIR]
                              [--pipelines-only] [--legacy-route] [--json]
"""

from __future__ import annotations

import argparse
import contextlib
import hashlib
import json
import os
import shutil
import subprocess
import sys
import uuid
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import aot_pipelines as aot  # noqa: E402
import lavender_common as common  # noqa: E402

ROUTE = common.ROOT / "config" / "render-tests" / "lifecycle" / "shader_capture.fh2test"
SKIPPED = "fh2-vulkan-preparation-skipped.json"
STORAGE = (("cache/shaders/shareable", ("*.xsh", "*.vk.xpso")),
           ("cache/shaders", ("*.vkpipelinecache.*.bin",)))
ROUTE_TIMEOUT = 3600
CATALOG = common.ROOT / "config" / "aot-pipelines.json"
AOT_FILE = f"{common.TITLE_ID}.fbo.aot.xpso"
AOT_RECORD = "aot-pipelines.json"
CONTENT = Path("user") / common.CONTENT_USER / common.TITLE_ID / "00000002"


def event(percent: int, message: str, as_json: bool) -> None:
    """The launchers' progress protocol (`::lavender::`), on stderr."""
    common.emit_event("shaders", percent, message, as_json)


def build_key(build: Path) -> str:
    executable = build / common.EXECUTABLE
    if not executable.is_file():
        return "none"
    info = executable.stat()
    return f"{info.st_size} {info.st_mtime_ns}"


def stored(cache: Path) -> list[Path]:
    folder = cache / "shaders" / "shareable"
    xpso = sorted(folder.glob("*.vk.xpso")) if folder.is_dir() else []
    if xpso:
        return xpso
    aot_file = folder / AOT_FILE
    shader_root = cache / "shaders"
    if aot_file.is_file() and shader_root.is_dir():
        return sorted(shader_root.glob("*.vkpipelinecache.*.bin"))
    return []


@contextlib.contextmanager
def preparation_lock(cache: Path):
    cache.mkdir(parents=True, exist_ok=True)
    with (cache / "fh2-preparation.lock").open("a+b") as lock:
        try:
            if common.WINDOWS:
                import msvcrt
                lock.seek(0)
                msvcrt.locking(lock.fileno(), msvcrt.LK_NBLCK, 1)
            else:
                import fcntl
                fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except OSError:
            raise common.CommandError("Another launcher is preparing graphics for this "
                                      "installation. Wait for it to finish.") from None
        yield


def route_completed(state: Path) -> bool:
    completions = 0
    logs = state / "logs"
    if not logs.is_dir():
        return False
    for log in logs.glob("*.jsonl"):
        for line in log.read_text(encoding="utf-8", errors="replace").splitlines():
            try:
                ev = json.loads(line).get("event")
                completions += ev in ("fh2.render_test.complete", "fh1.render_test.complete")
            except (ValueError, AttributeError):
                continue
    return completions == 1


def precompile_completed(state: Path) -> dict | None:
    found = None
    logs = state / "logs"
    if not logs.is_dir():
        return None
    for log in logs.glob("*.jsonl"):
        for line in log.read_text(encoding="utf-8", errors="replace").splitlines():
            try:
                entry = json.loads(line)
            except (ValueError, AttributeError):
                continue
            if isinstance(entry, dict) and entry.get("event") in (
                    "fh2.aot_precompile.complete", "fh1.aot_precompile.complete"):
                found = entry
    return found


def keep_storage(route_state: Path, state: Path, replace_driver_cache: bool = False) -> int:
    copied = 0
    for relative, patterns in STORAGE:
        source, destination = route_state / relative, state / relative
        replace = replace_driver_cache and relative == "cache/shaders"
        for pattern in patterns:
            for file in sorted(source.glob(pattern)) if source.is_dir() else []:
                target = destination / file.name
                if not file.is_file() or (not replace and target.exists()):
                    continue
                destination.mkdir(parents=True, exist_ok=True)
                temporary = target.with_name(f"{target.name}.{uuid.uuid4().hex}.tmp")
                shutil.copyfile(file, temporary)
                os.replace(temporary, target)
                copied += 1
    return copied


def _aot_current(record_path: Path, catalog_hash: str, content_ids: list[str]) -> bool:
    try:
        saved = json.loads(record_path.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return False
    if not isinstance(saved, dict):
        return False
    if str(saved.get("catalog", "")).upper() != catalog_hash.upper():
        return False
    saved_content = saved.get("content")
    if saved_content is None:
        return not content_ids
    return saved_content == content_ids


def prepare_aot(state: Path, game: Path, build: Path, as_json: bool,
                update: Path | None = None, force: bool = False) -> str:
    """Writes the ahead-of-time pipelines; returns what happened, for the log."""
    cache = state / "cache"
    output = cache / "shaders" / "shareable" / AOT_FILE
    content = state / CONTENT
    packages = sorted(path for path in content.iterdir() if path.is_dir()) if content.is_dir() else []
    package_ids = [path.name for path in packages]
    catalog_hash = hashlib.sha256(CATALOG.read_bytes()).hexdigest().upper() if CATALOG.is_file() else None
    if catalog_hash is None:
        return "no catalog"
    if not force and output.is_file() and _aot_current(cache / AOT_RECORD, catalog_hash, package_ids):
        return "ready"
    extractor = build / common.EXTRACTOR
    if not extractor.is_file():
        return f"skipped: {extractor} is not built"
    event(0, "Preparing Vulkan pipelines for free roam from the game files.", as_json)
    work = common.ROOT / ".local" / "aot" / f"aot-pipelines-{uuid.uuid4().hex}"
    work.mkdir(parents=True, exist_ok=True)
    resolved_update = update if update is not None else common.default_update_root()
    try:
        extra_args: list[str] = []
        if resolved_update.is_dir():
            extra_args += ["--content-root", str(resolved_update)]
        for path in packages:
            extra_args += ["--content-root", str(path)]
        codegen_xex = common.ROOT / ".local" / "game" / "codegen" / "default.xex"
        if codegen_xex.is_file():
            image = work / "default.v2.bin"
            extracted = subprocess.run(
                [str(extractor), "--xex-image", str(codegen_xex), str(image), "--apply-patch"],
                capture_output=True, text=True, errors="replace")
            if extracted.returncode:
                return (f"skipped: patched executable extraction failed "
                        f"({extracted.stderr.strip()[-300:]})")
            extra_args += ["--executable-image", str(image)]
        command = [common.python_executable(), "-I",
                   str(common.ROOT / "tools" / "extract_shader_corpus.py"),
                   str(game), "--output", str(work / "corpus.json"),
                   "--binary-dir", str(work / "corpus"),
                   "--archive-extractor", str(extractor), *extra_args]
        completed = subprocess.run(command, capture_output=True, text=True, errors="replace")
        if completed.returncode:
            return f"skipped: shader extraction failed ({completed.stderr.strip()[-300:]})"
        result = aot.generate(work / "corpus", CATALOG, output)
        common.write_json_atomic(cache / AOT_RECORD, {
            "schema_version": 1, "catalog": catalog_hash, "content": package_ids,
        })
    except (OSError, ValueError) as error:
        return f"skipped: {error}"
    finally:
        shutil.rmtree(work, ignore_errors=True)
    return f"{result['pipelines']} pipelines from {result['shaders']} shaders"


def prepare(state: Path, game: Path, build: Path, as_json: bool,
            update: Path | None = None, legacy_route: bool = False) -> dict:
    """Returns {"shaders": "ready" | "prepared" | "skipped", "message", "aot"}."""
    common.require_game_closed("preparing graphics")
    with preparation_lock(state / "cache"):
        pipelines = prepare_aot(state, game, build, as_json, update=update)
    result = prepare_route(state, game, build, as_json, update=update, legacy_route=legacy_route)
    result["aot"] = pipelines
    return result


def prepare_route(state: Path, game: Path, build: Path, as_json: bool,
                  update: Path | None = None, legacy_route: bool = False) -> dict:
    cache = state / "cache"
    skipped = cache / SKIPPED
    key = build_key(build)
    try:
        previous = json.loads(skipped.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        previous = None
    if stored(cache) or (isinstance(previous, dict) and previous.get("build") == key):
        event(100, "Vulkan shaders are prepared.", as_json)
        return {"shaders": "ready", "message": "Vulkan shaders are prepared."}
    with preparation_lock(cache):
        common.write_json_atomic(skipped, {"schema_version": 1, "build": key})
        work = common.ROOT / ".local" / "aot" / f"vulkan-preparation-{uuid.uuid4().hex}"
        route_state = work / "state"
        (route_state / "config").mkdir(parents=True)
        config = state / "config" / "lavender_shift.toml"
        if config.is_file():
            shutil.copyfile(config, route_state / "config" / "lavender_shift.toml")
        pipelines = cache / "shaders" / "shareable" / AOT_FILE
        use_aot_precompile = (not legacy_route) and pipelines.is_file()
        if pipelines.is_file():
            (route_state / "cache" / "shaders" / "shareable").mkdir(parents=True)
            shutil.copyfile(pipelines, route_state / "cache" / "shaders" / "shareable" / AOT_FILE)

        def skip(reason: str) -> dict:
            message = (f"Vulkan shader preparation was skipped: {reason} The first race may "
                       f"stutter while shaders are prepared. Details: {work}")
            event(100, message, as_json)
            return {"shaders": "skipped", "message": message}

        update_args = ["--update-root", str(update)] if update is not None else []
        if use_aot_precompile:
            event(0, "Preparing Vulkan shaders: compiling ahead-of-time pipelines into the "
                     "driver cache.", as_json)
            command = [common.python_executable(), str(common.ROOT / "tools" / "lavender.py"),
                       "launch", "--state-root", str(route_state), "--game-root", str(game),
                       *update_args, "--build-directory", str(build), "--skip-shader-preparation",
                       "--hidden", "--timeout", str(ROUTE_TIMEOUT), "--json", "--",
                       "--lavender_precompile_aot_shaders=true"]
        else:
            event(0, "Preparing Vulkan shaders: playing the opening once, hidden. This takes a few "
                     "minutes, once.", as_json)
            command = [common.python_executable(), str(common.ROOT / "tools" / "lavender.py"),
                       "launch", "--state-root", str(route_state), "--game-root", str(game),
                       *update_args, "--build-directory", str(build), "--render-test-script",
                       str(ROUTE), "--render-test-output", str(work / "output"),
                       "--include-opening-movies", "--hidden", "--timeout", str(ROUTE_TIMEOUT),
                       "--json"]
        try:
            completed = subprocess.run(command, capture_output=True, text=True, errors="replace")
        except OSError as error:
            return skip(f"shader preparation did not start ({error}).")
        lines = [line for line in completed.stdout.splitlines() if line.startswith("{")]
        try:
            result = json.loads(lines[-1]).get("result") if lines else None
        except ValueError:
            result = None
        if use_aot_precompile:
            done = precompile_completed(route_state)
            if result != "normal-exit" or not done:
                return skip(f"ahead-of-time precompilation did not complete (result {result}).")
            copied = keep_storage(route_state, state, replace_driver_cache=True)
            if not stored(cache):
                return skip("ahead-of-time precompilation wrote no Vulkan driver pipeline cache.")
            shutil.rmtree(work, ignore_errors=True)
            message = (f"Vulkan shaders are prepared ahead-of-time ({done.get('pipelines', 0)} "
                       f"pipelines in {done.get('elapsed_ms', 0)} ms, {copied} cache files kept).")
            event(100, message, as_json)
            return {"shaders": "prepared", "message": message, "copied": copied,
                    "mode": "aot-precompile", "pipelines": done.get("pipelines", 0),
                    "elapsed_ms": done.get("elapsed_ms", 0)}
        if result != "normal-exit" or not route_completed(route_state):
            return skip(f"the preparation route did not complete (result {result}).")
        copied = keep_storage(route_state, state)
        if not stored(cache):
            return skip("the preparation route wrote no Vulkan pipeline storage.")
        shutil.rmtree(work, ignore_errors=True)
        message = f"Vulkan shaders are prepared ({copied} storage files kept)."
        event(100, message, as_json)
        return {"shaders": "prepared", "message": message, "copied": copied}


def run(args: argparse.Namespace) -> dict:
    build = (args.build_directory or common.build_directory()).resolve()
    if not (build / common.EXECUTABLE).is_file():
        raise common.CommandError(f"the game is not built at {build}")
    state = common.state_root(args.state_root)
    game = common.game_root(args.game_root)
    update = common.update_root(args.update_root)
    if args.pipelines_only:
        pipelines = prepare_aot(state, game, build, args.json, update=update, force=args.force)
        event(100, f"Ahead-of-time Vulkan pipelines: {pipelines}.", args.json)
        return {"aot": pipelines}
    return prepare(state, game, build, args.json, update=update, legacy_route=args.legacy_route)


def add_parser(commands) -> None:
    parser = commands.add_parser("prepare-shaders",
                                 help="fill Vulkan shader storage before the first start")
    parser.add_argument("--state-root", type=Path)
    parser.add_argument("--game-root", type=Path)
    parser.add_argument("--update-root", type=Path)
    parser.add_argument("--build-directory", type=Path)
    parser.add_argument("--pipelines-only", action="store_true",
                        help="only write the ahead-of-time pipeline list")
    parser.add_argument("--force", action="store_true",
                        help="rebuild even when the AOT pipeline record is current")
    parser.add_argument("--legacy-route", action="store_true",
                        help="run the legacy hidden opening route instead of pure-AOT precompile")
    parser.add_argument("--json", action="store_true")


def main(args: argparse.Namespace) -> int:
    return common.run_command(run, args)
