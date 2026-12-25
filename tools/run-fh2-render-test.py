#!/usr/bin/env python3
"""Run one deterministic FH2 renderer scenario on an isolated seed copy."""

from __future__ import annotations

import argparse
import json
import os
import shutil
import subprocess
import sys
import tomllib
from pathlib import Path

from PIL import Image
import numpy as np


SCHEMA = "lavender-shift.fh2-render-test-result.v1"
HEADERS = ("lavender-shift-fh2-render-test-v1", "pinyon-shift-fh1-render-test-v1")


def load_events(path: Path) -> list[dict]:
    events: list[dict] = []
    for lineno, line in enumerate(path.read_text(encoding="utf-8", errors="replace").splitlines(), 1):
        line = line.strip()
        if not line:
            continue
        try:
            obj = json.loads(line)
        except json.JSONDecodeError as exc:
            raise ValueError(f"{path}:{lineno}: invalid JSONL") from exc
        if isinstance(obj, dict):
            events.append(obj)
    return events


def parse_script_captures(script_path: Path) -> list[tuple[int, str]]:
    lines = script_path.read_text(encoding="utf-8").splitlines()
    if not lines or lines[0].strip() not in HEADERS:
        raise ValueError(f"{script_path}: invalid render-test script header")
    captures: list[tuple[int, str]] = []
    for raw in lines[1:]:
        s = raw.strip()
        if not s or s.startswith("#"):
            continue
        parts = s.split()
        if parts[0] == "capture" and len(parts) == 3:
            captures.append((int(parts[1]), parts[2]))
    if not captures:
        raise ValueError(f"{script_path}: no captures defined")
    return captures


def prepare_isolated_state(seed: Path, run_state: Path) -> Path:
    if run_state.exists():
        shutil.rmtree(run_state)
    run_state.mkdir(parents=True, exist_ok=True)
    user_src = seed / "user" if (seed / "user").is_dir() else seed
    shutil.copytree(
        user_src,
        run_state / "user",
        ignore=shutil.ignore_patterns("backups", "photos", "crashes", "logs", "*.lock"),
    )
    if (seed / "config").is_dir() and not (run_state / "user" / "config").is_dir():
        shutil.copytree(seed / "config", run_state / "user" / "config")
    return run_state / "user"


def check_ppm_non_degenerate(path: Path) -> dict:
    arr = np.asarray(Image.open(path).convert("RGB"), dtype=np.uint8)
    lo = int(arr.min())
    hi = int(arr.max())
    mean = float(arr.mean())
    if hi - lo < 4 or mean < 0.2 or mean > 254.8:
        raise RuntimeError(f"{path.name}: blank or degenerate capture (min={lo}, max={hi}, mean={mean:.2f})")
    return {
        "file": str(path),
        "width": int(arr.shape[1]),
        "height": int(arr.shape[0]),
        "min": lo,
        "max": hi,
        "mean": round(mean, 3),
    }


def run(args: argparse.Namespace) -> dict:
    repo_root = Path(__file__).resolve().parents[1]
    scenario = args.scenario.resolve()
    state_seed = args.state_root.resolve()
    build_dir = args.build_directory.resolve()
    output = args.output.resolve()
    if output.exists():
        raise RuntimeError(f"refusing to reuse existing output directory: {output}")

    exe = build_dir / ("lavender_shift.exe" if sys.platform == "win32" else "lavender_shift")
    if not exe.is_file():
        raise RuntimeError(f"missing executable: {exe}")

    disc = (args.disc_root or (repo_root / ".local" / "game" / "disc")).resolve()
    update = (args.update_root or (repo_root / ".local" / "game" / "update")).resolve()
    if not disc.is_dir() or not update.is_dir():
        raise RuntimeError(f"missing FH2 disc/update dirs: {disc}, {update}")

    captures = parse_script_captures(scenario)
    run_state_root = Path(str(output) + ".state")
    user_root = prepare_isolated_state(state_seed, run_state_root)
    logs_dir = user_root / "logs"
    logs_dir.mkdir(parents=True, exist_ok=True)
    previous_logs = set(logs_dir.glob("*.jsonl"))

    aot_xpso = user_root / "cache" / "shaders" / "shareable" / "4D530AA4.fbo.aot.xpso"
    if sys.platform == "win32" and not aot_xpso.is_file():
        prep = repo_root / "tools" / "prepare_shaders.ps1"
        if prep.is_file():
            subprocess.run(
                ["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", str(prep), "-UserRoot", str(user_root)],
                cwd=str(repo_root),
                check=False,
            )

    cmd = [
        str(exe),
        f"--game_data_root={disc}",
        f"--update_data_root={update}",
        f"--user_data_root={user_root}",
        "--xex_apply_patches=true",
        "--gpu_backend=vulkan",
        "--xam_xstudio_request_unsupported=true",
        "--gpu_read_pointer_publish_dwords=1024",
        f"--log_file={logs_dir / 'runtime.log'}",
        f"--fh2_render_test_script={scenario}",
        f"--fh2_render_test_output={output}",
    ]
    for ga in args.game_argument:
        cmd.append(ga)

    env = dict(os.environ)
    env["LAVENDER_SHIFT_FH2_RENDER_TEST_SCRIPT"] = str(scenario)
    env["LAVENDER_SHIFT_FH2_RENDER_TEST_OUTPUT"] = str(output)

    print(f"[run-fh2] Launching: {' '.join(cmd)}")
    proc = subprocess.run(
        cmd,
        cwd=str(build_dir),
        capture_output=True,
        text=True,
        timeout=args.timeout + 30,
        env=env,
        check=False,
    )
    if proc.returncode != 0:
        raise RuntimeError(
            f"FH2 render test failed (exit {proc.returncode}):\nSTDOUT:\n{proc.stdout}\nSTDERR:\n{proc.stderr}"
        )

    new_logs = sorted(set(logs_dir.glob("*.jsonl")) - previous_logs)
    if len(new_logs) != 1:
        raise RuntimeError(f"expected one new JSONL session log in {logs_dir}, found {len(new_logs)}")
    event_log = new_logs[0]
    events = load_events(event_log)
    failures = [
        e for e in events
        if str(e.get("event", "")).endswith(".failure")
        or str(e.get("event", "")) in {"process.crash", "device.lost"}
    ]
    if failures:
        raise RuntimeError(f"render test diagnostic failure: {failures[0]}")

    by_name: dict[str, list[dict]] = {}
    for ev in events:
        by_name.setdefault(str(ev.get("event", "")), []).append(ev)
    configured = by_name.get("fh2.render_test.configured", [])
    completed = by_name.get("fh2.render_test.complete", [])
    captured_events = by_name.get("fh2.render_test.capture", [])
    if len(configured) != 1 or len(completed) != 1:
        raise RuntimeError("FH2 render test did not configure and complete cleanly")
    if len(captured_events) != len(captures):
        raise RuntimeError(f"expected {len(captures)} captures, got {len(captured_events)}")

    runtime_log = user_root / "logs" / "runtime.log"
    if not runtime_log.is_file():
        runtime_log = build_dir / "rexglue.log"
    runtime_text = runtime_log.read_text(encoding="utf-8", errors="ignore").lower() if runtime_log.is_file() else ""
    for bad in ("device_removed", "device_hung", "device_lost", "vk_error_device_lost"):
        if bad in runtime_text:
            raise RuntimeError(f"runtime log contains GPU failure: {bad}")

    captured_by_key = {(str(e.get("frame")), str(e.get("name"))): e for e in captured_events}
    image_results = []
    for frame, name in captures:
        ev = captured_by_key.get((str(frame), name))
        if ev is None:
            raise RuntimeError(f"missing capture event for frame={frame} name={name}")
        img_path = output / f"{name}.ppm"
        info = check_ppm_non_degenerate(img_path)
        info["frame"] = frame
        info["game_mode"] = int(ev.get("game_mode", "0"))
        if ev.get("vehicle_pose_valid") == "1":
            info["vehicle_pose"] = {
                ax: float(ev[f"vehicle_{ax}"]) for ax in ("x", "y", "z")
            }
        image_results.append(info)

    result = {
        "schema": SCHEMA,
        "result": "pass",
        "scenario": str(scenario),
        "state_root": str(run_state_root),
        "user_root": str(user_root),
        "event_log": str(event_log),
        "captures": image_results,
        "game_arguments": list(args.game_argument),
    }
    (output / "result.json").write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
    return result


def main() -> int:
    ap = argparse.ArgumentParser(description="Run a deterministic FH2 renderer scenario.")
    ap.add_argument("scenario", type=Path)
    ap.add_argument("--state-root", type=Path, required=True)
    ap.add_argument("--output", type=Path, required=True)
    ap.add_argument("--build-directory", type=Path, default=Path("out/build/win-amd64-release"))
    ap.add_argument("--disc-root", type=Path)
    ap.add_argument("--update-root", type=Path)
    ap.add_argument("--timeout", type=int, default=240)
    ap.add_argument("--game-argument", action="append", default=[])
    args = ap.parse_args()
    try:
        res = run(args)
    except Exception as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1
    print(json.dumps(res, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
