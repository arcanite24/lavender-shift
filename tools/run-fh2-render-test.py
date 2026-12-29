#!/usr/bin/env python3
"""Run one deterministic FH2 renderer scenario on an isolated seed copy."""

from __future__ import annotations

import argparse
import csv
import hashlib
import json
import math
import os
import re
import shutil
import struct
import subprocess
import sys
import tomllib
from datetime import datetime, timezone
from pathlib import Path
from typing import Any


SCHEMA = "lavender-shift.fh2-render-test-result.v1"
PERF_SUMMARY_SCHEMA = "lavender-shift.performance-summary.v1"
HEADER = "lavender-shift-fh2-render-test-v1"
HEADERS = (HEADER, "pinyon-shift-fh1-render-test-v1")
# Keys a `hostkey` step may press (src/fh2_render_test.cpp ParseHostKey).
HOST_KEYS = {
    "f3", "f5", "f6", "f7", "f8", "f9", "f10", "f12",
    "enter", "escape", "up", "down", "left", "right", "space",
    "q", "e", "r", "t", "tab",
}
PASS_FAMILY = re.compile(
    r"FH[12] V5 pass family (?P<family>[0-9A-F]{16}): attachment "
    r"(?P<attachment>[0-9A-F]{16}), first family (?P<first_family>[0-9A-F]{16}), "
    r"first draw (?P<first_draw>[0-9A-F]{16}), copy (?P<copy>[0-9A-F]{16}), "
    r"samples (?P<samples>\d+), draws (?P<minimum>\d+)-(?P<maximum>\d+) "
    r"\(average (?P<average_draws>\d+)\), total (?P<total_ns>\d+) ns, "
    r"average (?P<average_ns>\d+) ns, maximum (?P<maximum_ns>\d+) ns"
    r"(?:, average draw (?P<average_draw_ns>\d+) ns, average resolve "
    r"(?P<average_resolve_ns>\d+) ns, maximum resolve "
    r"(?P<maximum_resolve_ns>\d+) ns)?"
)
DEFAULT_IMAGE_LIMITS = (12.0, 30.0, 0.60)
MARKETPLACE_CONTENT = "0000000000000000"
FH2_TITLE_ID = 0x4D530AA4
PNSP_MAGIC = b"PNYNSHPK"
PNSP_HEADER = struct.Struct("<8sIIIIQQQ32sIIIIIIII")
PNSP_BACKENDS = {1: "d3d12", 2: "vulkan"}

PERF_REQUIRED_COLUMNS = {
    "frame_time_us",
    "fps",
    "draw_calls",
    "command_buffer_stalls",
    "texture_cache_hits",
    "texture_cache_misses",
    "pipeline_cache_hits",
    "pipeline_cache_misses",
}
PERF_TOTAL_COLUMNS = (
    "draw_calls",
    "command_buffer_stalls",
    "texture_cache_hits",
    "texture_cache_misses",
    "pipeline_cache_hits",
    "pipeline_cache_misses",
)
PERF_MEMEXPORT_COLUMNS = (
    "memexport_draws",
    "memexport_bytes",
    "memexport_sync_fallbacks",
    "memexport_queue_waits",
    "memexport_fence_waits",
)
PERF_RESOLVE_READBACK_COLUMNS = (
    "resolve_readback_requests",
    "resolve_readback_bytes",
    "resolve_readback_fast_copies",
    "resolve_readback_cache_misses",
    "resolve_readback_full_waits",
    "resolve_readback_wait_time_ns",
)
PERF_XMA_STALL_COLUMNS = (
    "xma_no_space_stalls",
    "xma_no_progress_stalls",
    "xma_stall_recoveries",
)
PERF_PRESENTATION_COLUMNS = (
    "guest_vblank_count",
    "guest_vblank_delta_ns",
    "simulation_tick_count",
    "source_frame_count",
    "present_count",
    "present_delta_ns",
    "present_queue_depth",
    "present_deadline_misses",
    "duplicate_present_count",
    "dropped_present_count",
)
PERF_SIMULATION_TIME_COLUMNS = (
    "simulation_time_ns",
    "simulation_delta_invalid",
)
PERF_NATIVE_GPU_TIMING_COLUMNS = (
    "guest_frame_gpu_time_ns",
    "native_composition_gpu_time_ns",
    "native_selection_gpu_time_ns",
    "guest_frame_gpu_timing_samples",
    "native_composition_gpu_timing_samples",
    "native_selection_gpu_timing_samples",
    "native_gpu_timing_drops",
)


def git_revision(path: Path) -> str | None:
    """HEAD of the checkout at path, with -dirty for uncommitted changes."""
    try:
        head = subprocess.run(
            ["git", "rev-parse", "--short=12", "HEAD"],
            cwd=path,
            capture_output=True,
            text=True,
            check=True,
        ).stdout.strip()
        dirty = subprocess.run(
            ["git", "status", "--porcelain", "--untracked-files=no"],
            cwd=path,
            capture_output=True,
            text=True,
            check=True,
        ).stdout
    except (OSError, subprocess.CalledProcessError):
        return None
    return head + ("-dirty" if dirty.strip() else "")


def build_provenance(build_directory: Path | None, configuration: str | None) -> dict[str, Any]:
    """The executable a run launches and the record its build wrote."""
    root = Path(__file__).resolve().parents[1]
    if build_directory is None:
        preset = "win-amd64-" + (configuration or "Release").lower()
        build_directory = root / "out" / "build" / preset
    executable = build_directory / ("lavender_shift.exe" if sys.platform == "win32" else "lavender_shift")
    result: dict[str, Any] = {"directory": str(build_directory)}
    if executable.is_file():
        digest = hashlib.sha256()
        with executable.open("rb") as handle:
            for chunk in iter(lambda: handle.read(1 << 20), b""):
                digest.update(chunk)
        result["executable_sha256"] = digest.hexdigest().upper()
    for record_name in ("lavender_shift_build.json", "pinyon_shift_build.json"):
        record = build_directory / record_name
        if record.is_file():
            try:
                result["record"] = json.loads(record.read_text(encoding="utf-8-sig"))
            except ValueError:
                result["record"] = None
            recorded = (result.get("record") or {}).get("executable_sha256", "")
            result["record_matches_executable"] = recorded.upper() == result.get("executable_sha256")
            break
    return result


def run_config(state_root: Path) -> dict[str, Any] | None:
    """The settings the run's game read, after its own migrations."""
    for candidate in (
        state_root / "user" / "config" / "lavender_shift.toml",
        state_root / "config" / "lavender_shift.toml",
    ):
        try:
            return tomllib.loads(candidate.read_text(encoding="utf-8"))
        except (OSError, tomllib.TOMLDecodeError):
            continue
    return None


def parse_cpu_list(text: str) -> list[int]:
    """'0,2,4,6' or '0-7' (or both) as sorted logical processor numbers."""
    cpus: set[int] = set()
    for item in text.split(","):
        first, _, last = item.strip().partition("-")
        start, end = int(first), int(last or first)
        if start < 0 or start > end or end >= 64:
            raise ValueError(f"bad processor list: {text}")
        cpus.update(range(start, end + 1))
    return sorted(cpus)


# Keeps one logical processor busy; run pinned by its parent.
BUSY_LOOP = "while True:\n    pass\n"


class LowSpecSimulation:
    """Sibling load and a VRAM balloon around one game run."""

    def __init__(self, args: argparse.Namespace) -> None:
        self.args = args
        self.load: list[subprocess.Popen] = []
        self.balloon: subprocess.Popen | None = None
        self.balloon_report: dict[str, Any] | None = None

    def __enter__(self) -> "LowSpecSimulation":
        try:
            if self.args.sibling_load:
                self._start_load(parse_cpu_list(self.args.sibling_load))
            if self.args.vram_balloon_gb:
                self._start_balloon(self.args.vram_balloon_gb)
        except BaseException:
            self.__exit__(None, None, None)
            raise
        return self

    def _start_load(self, cpus: list[int]) -> None:
        import ctypes

        kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
        kernel32.SetProcessAffinityMask.argtypes = [ctypes.c_void_p, ctypes.c_size_t]
        for cpu in cpus:
            process = subprocess.Popen([sys.executable, "-c", BUSY_LOOP])
            self.load.append(process)
            if not kernel32.SetProcessAffinityMask(int(process._handle), 1 << cpu):
                raise OSError(f"could not pin the load to processor {cpu}")

    def _start_balloon(self, gigabytes: float) -> None:
        build = (
            self.args.build_directory
            or Path(__file__).resolve().parents[1] / "out" / "build" / "win-amd64-release"
        )
        executable = Path(build) / "lavender_shift_vram_balloon.exe"
        if not executable.is_file():
            fallback = Path(build) / "pinyon_shift_vram_balloon.exe"
            executable = fallback if fallback.is_file() else executable
        if not executable.is_file():
            raise ValueError(f"{executable} is missing: build the vram_balloon target")
        self.balloon = subprocess.Popen(
            [str(executable), f"{gigabytes:g}"],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            text=True,
        )
        assert self.balloon.stdout is not None
        line = self.balloon.stdout.readline()
        if not line:
            raise RuntimeError("the VRAM balloon exited before holding memory")
        self.balloon_report = json.loads(line)

    def __exit__(self, *_exc: object) -> None:
        for process in self.load:
            process.kill()
            process.wait()
        if self.balloon:
            if self.balloon.stdin:
                self.balloon.stdin.close()
            try:
                self.balloon.wait(timeout=30)
            except subprocess.TimeoutExpired:
                self.balloon.kill()
                self.balloon.wait()

    def summary(self) -> dict[str, Any] | None:
        if not (self.args.host_cpus or self.args.sibling_load or self.args.vram_balloon_gb):
            return None
        return {
            "kind": "sensitivity",
            "host_cpus": self.args.host_cpus,
            "sibling_load": self.args.sibling_load,
            "vram_balloon": self.balloon_report,
        }


def _extended_win_path(path: Path) -> Path:
    if sys.platform != "win32":
        return path
    value = str(path.resolve())
    if value.startswith("\\\\?\\"):
        return Path(value)
    return Path("\\\\?\\UNC\\" + value[2:] if value.startswith("\\\\") else "\\\\?\\" + value)


def skip_private_content(directory: str, names: list[str]) -> set[str]:
    """Leave Marketplace content / mods for link_or_copy and drop scratch/cache/logs."""
    skipped = {
        name
        for name in names
        if name.startswith("staging-")
        or name in {"backups", "photos", "crashes", "logs", "cache"}
        or name.endswith(".lock")
    }
    base = Path(directory).name
    if base == "user" or MARKETPLACE_CONTENT in names:
        if MARKETPLACE_CONTENT in names:
            skipped.add(MARKETPLACE_CONTENT)
    if "mods" in names:
        skipped.add("mods")
    return skipped


def link_or_copy(source: str, destination: str) -> None:
    try:
        os.link(source, destination)
    except OSError:
        shutil.copy2(source, destination)


def prepare_isolated_state(source: Path, destination: Path) -> Path:
    """Create an isolated run state copy, hard-linking large read-only subdirs."""
    raw_dest = destination.resolve()
    src_ext = _extended_win_path(source)
    dst_ext = _extended_win_path(destination)
    dst_ext.mkdir(parents=True)

    has_user_subdir = (src_ext / "user").is_dir()
    user_src = src_ext / "user" if has_user_subdir else src_ext

    shutil.copytree(user_src, dst_ext / "user", ignore=skip_private_content)

    # Hard-link read-only Marketplace DLC content (potentially many GB) instead of copying.
    content = user_src / MARKETPLACE_CONTENT
    if content.is_dir():
        shutil.copytree(content, dst_ext / "user" / MARKETPLACE_CONTENT, copy_function=link_or_copy)

    # Hard-link mods/ whether located under seed/mods or seed/user/mods.
    for mods_src, mods_dst in (
        (src_ext / "mods", dst_ext / "mods"),
        (user_src / "mods", dst_ext / "user" / "mods"),
    ):
        if mods_src.is_dir() and not mods_dst.exists():
            shutil.copytree(mods_src, mods_dst, ignore=skip_private_content, copy_function=link_or_copy)

    # Copy top-level config, dlc, and auxiliary user-* profiles when seed uses structured layout.
    if has_user_subdir:
        profiles = tuple(sorted(p.name for p in src_ext.glob("user-*") if p.is_dir()))
        for name in ("config", "dlc") + profiles:
            src_dir = src_ext / name
            if src_dir.is_dir():
                shutil.copytree(src_dir, dst_ext / name, ignore=skip_private_content)
        if (src_ext / "config").is_dir() and not (dst_ext / "user" / "config").is_dir():
            shutil.copytree(src_ext / "config", dst_ext / "user" / "config")

    return raw_dest / "user"


def resolve_disc_shader_corpus(path: Path) -> Path:
    for candidate in (path, path / "ucode"):
        if candidate.is_dir() and (
            (candidate / "corpus.blob").is_file() or next(candidate.glob("*.bin"), None)
        ):
            return candidate.resolve()
    raise ValueError(
        "--disc-shader-corpus-dir contains no corpus.blob or .bin shaders (directly or in ucode/)"
    )


def seed_vulkan_shader_storage(source: Path, destination: Path) -> list[str]:
    """Copy Vulkan shader/pipeline storage and persisted driver cache into an isolated state."""
    source_candidates = (
        source / "user" / "cache" / "shaders" / "shareable",
        source / "cache" / "shaders" / "shareable",
    )
    source_directory = next((p for p in source_candidates if p.is_dir()), source_candidates[-1])
    names = sorted(
        path.name
        for pattern in ("*.xsh", "*.fbo.vk.xpso", "*.fbo.vk.signs.xpso", "*.fbo.aot.xpso")
        for path in source_directory.glob(pattern)
        if path.is_file()
    )
    if not names:
        raise ValueError(f"missing Vulkan shader storage below {source_directory}")
    base_dest = destination / "user" if (destination / "user").is_dir() else destination
    destination_directory = base_dest / "cache" / "shaders" / "shareable"
    destination_directory.mkdir(parents=True, exist_ok=True)
    for name in names:
        shutil.copy2(source_directory / name, destination_directory / name)
    for path in sorted(source_directory.parent.glob("*.vkpipelinecache.*.bin")):
        if path.is_file():
            shutil.copy2(path, destination_directory.parent / path.name)
            names.append(path.name)
    return names


def stage_shader_pack(pack_path: Path, state_root: Path) -> Path:
    """Stage a .pnsp shader pack into cache/shaders/shareable/."""
    pack = pack_path.resolve()
    if not pack.is_file():
        raise ValueError(f"missing shader pack: {pack}")
    helper = Path(__file__).with_name("native-shader-pack.py")
    base_dest = state_root / "user" if (state_root / "user").is_dir() else state_root
    if helper.is_file():
        stage = subprocess.run(
            [sys.executable, str(helper), "stage", str(pack), "--state-root", str(base_dest)],
            capture_output=True,
            text=True,
            check=True,
        )
        return Path(json.loads(stage.stdout)["destination"])

    data = pack.read_bytes()
    dest_name = pack.name
    if len(data) >= PNSP_HEADER.size and data[:8] == PNSP_MAGIC:
        fields = PNSP_HEADER.unpack_from(data, 0)
        version = fields[1]
        backend_id = fields[11]
        device_features = fields[12]
        flags = fields[13]
        scale_x = fields[14]
        scale_y = fields[15]
        if scale_x != scale_y or scale_x == 0:
            raise ValueError("shader pack requires equal non-zero X and Y scales")
        backend = PNSP_BACKENDS.get(backend_id)
        if not backend:
            raise ValueError(f"unknown shader pack backend id: {backend_id}")
        dest_name = (
            f"{FH2_TITLE_ID:08X}.fh1-native-v{version}.{backend}."
            f"{device_features:02X}.{flags:02X}.{scale_x}x{scale_y}.pnsp"
        )
    dest = base_dest / "cache" / "shaders" / "shareable" / dest_name
    dest.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(pack, dest)
    return dest


def require_image_reference(
    image_limits: dict[str, tuple[float, float, float]],
    baseline_dir: Path | None,
    record_baseline: bool,
) -> None:
    if image_limits and not baseline_dir and not record_baseline:
        raise ValueError(
            "scenario has image expectations; pass --baseline-dir or --record-baseline"
        )


def compare_vehicle_poses(
    captures: list[dict[str, Any]],
    baseline_captures: list[dict[str, Any]],
    maximum_distance: float,
) -> list[dict[str, Any]]:
    baseline_by_frame = {capture["frame"]: capture for capture in baseline_captures}
    comparisons = []
    for capture in captures:
        baseline = baseline_by_frame.get(capture["frame"])
        if not baseline or "vehicle_pose" not in capture or "vehicle_pose" not in baseline:
            raise RuntimeError(f"missing vehicle pose baseline for frame {capture['frame']}")
        distance = math.dist(
            (capture["vehicle_pose"][axis] for axis in ("x", "y", "z")),
            (baseline["vehicle_pose"][axis] for axis in ("x", "y", "z")),
        )
        comparisons.append({"frame": capture["frame"], "distance": round(distance, 6)})
        if distance > maximum_distance:
            raise RuntimeError(
                f"vehicle pose at frame {capture['frame']} differs by "
                f"{distance:.3f} m (maximum {maximum_distance:.3f} m)"
            )
    return comparisons


def parse_scenario(
    path: Path,
) -> tuple[
    list[tuple[int, str]],
    int,
    dict[str, tuple[float, float, float]],
    tuple[float, float, float, float] | None,
    float | None,
    tuple[float, float, int] | None,
    list[tuple[str, str, float]],
    set[str],
    list[set[str]],
]:
    lines = path.read_text(encoding="utf-8").splitlines()
    if not lines or lines[0].strip() not in HEADERS:
        raise ValueError("unsupported FH2 render-test schema")
    captures: list[tuple[int, str]] = []
    stop = 0
    image_limits: dict[str, tuple[float, float, float]] = {}
    performance_limits = None
    distinct_presentation_min = None
    simulation_time_limits = None
    capture_mae_minimums: list[tuple[str, str, float]] = []
    race_hud_captures: set[str] = set()
    race_hud_any_groups: list[set[str]] = []
    previous_input = -1
    previous_wait = 0
    previous_hostkey = -1
    first_input = None
    clock_seen = False

    for number, raw in enumerate(lines[1:], 2):
        line = raw.strip()
        if line.startswith("# clock-hz "):
            if clock_seen:
                raise ValueError(f"line {number}: duplicate clock-hz directive")
            hz = int(line.split()[2])
            if not 1 <= hz <= 240:
                raise ValueError(f"line {number}: clock-hz out of range")
            clock_seen = True
            continue
        if line.startswith("# expect-image "):
            fields = line.split()
            if len(fields) != 6:
                raise ValueError(f"line {number}: invalid image expectation")
            limits = (float(fields[3]), float(fields[4]), float(fields[5]))
            if any(value < 0 for value in limits) or limits[2] > 1:
                raise ValueError(f"line {number}: invalid image limits")
            image_limits[fields[2]] = limits
            continue
        if line.startswith("# expect-performance "):
            fields = line.split()
            if len(fields) != 6 or performance_limits is not None:
                raise ValueError(f"line {number}: invalid performance expectation")
            performance_limits = (
                float(fields[2]),
                float(fields[3]),
                float(fields[4]),
                float(fields[5]),
            )
            if any(value < 0 for value in performance_limits):
                raise ValueError(f"line {number}: invalid performance limits")
            continue
        if line.startswith("# expect-distinct-presentation "):
            fields = line.split()
            if len(fields) != 3 or distinct_presentation_min is not None:
                raise ValueError(f"line {number}: invalid distinct-presentation expectation")
            distinct_presentation_min = float(fields[2])
            if distinct_presentation_min < 0:
                raise ValueError(f"line {number}: invalid distinct-presentation minimum")
            continue
        if line.startswith("# expect-simulation-time "):
            fields = line.split()
            if len(fields) != 5 or simulation_time_limits is not None:
                raise ValueError(f"line {number}: invalid simulation-time expectation")
            simulation_time_limits = (float(fields[2]), float(fields[3]), int(fields[4]))
            if (
                simulation_time_limits[0] < 0
                or simulation_time_limits[0] > simulation_time_limits[1]
                or simulation_time_limits[2] < 0
            ):
                raise ValueError(f"line {number}: invalid simulation-time limits")
            continue
        if line.startswith("# expect-capture-mae "):
            fields = line.split()
            if len(fields) != 5:
                raise ValueError(f"line {number}: invalid capture-MAE expectation")
            minimum = float(fields[4])
            if minimum < 0:
                raise ValueError(f"line {number}: invalid capture-MAE minimum")
            capture_mae_minimums.append((fields[2], fields[3], minimum))
            continue
        if line.startswith("# expect-race-hud "):
            fields = line.split()
            if len(fields) != 3:
                raise ValueError(f"line {number}: invalid race-HUD expectation")
            race_hud_captures.add(fields[2])
            continue
        if line.startswith("# expect-race-hud-any "):
            fields = line.split()
            if len(fields) < 4:
                raise ValueError(f"line {number}: invalid race-HUD-any expectation")
            race_hud_any_groups.append(set(fields[2:]))
            continue
        if not line or line.startswith("#"):
            continue
        fields = line.split()
        if fields[0] == "input" and len(fields) == 9:
            frame = int(fields[1])
            if frame <= previous_input:
                raise ValueError(f"line {number}: input frames must increase")
            buttons = int(fields[2], 16)
            if not 0 <= buttons <= 0xFFFF:
                raise ValueError(f"line {number}: buttons out of range")
            values = [int(value) for value in fields[3:]]
            if not 0 <= values[0] <= 255 or not 0 <= values[1] <= 255:
                raise ValueError(f"line {number}: trigger is out of range")
            if any(value < -32768 or value > 32767 for value in values[2:]):
                raise ValueError(f"line {number}: stick is out of range")
            previous_input = frame
            if first_input is None:
                first_input = frame
        elif fields[0] == "wait" and (
            (len(fields) == 4 and fields[3] in ("vehicle", "freeroam"))
            or (len(fields) == 5 and fields[3] in ("vehicle-moved", "movie", "file"))
        ):
            if int(fields[1]) <= 0 or int(fields[2]) <= 0:
                raise ValueError(f"line {number}: invalid wait")
            if int(fields[1]) <= previous_wait:
                raise ValueError(f"line {number}: waits must be in increasing frame order")
            previous_wait = int(fields[1])
            if fields[3] == "vehicle-moved" and int(fields[4]) <= 0:
                raise ValueError(f"line {number}: invalid wait distance")
        elif fields[0] == "hostkey" and len(fields) == 3:
            if fields[2].lower() not in HOST_KEYS:
                raise ValueError(f"line {number}: unknown host key {fields[2]}")
            if int(fields[1]) <= previous_hostkey:
                raise ValueError(f"line {number}: host keys must be in increasing frame order")
            previous_hostkey = int(fields[1])
        elif fields[0] == "xamdialog" and len(fields) == 3:
            if fields[2] not in ("message", "keyboard", "achievements", "toast"):
                raise ValueError(f"line {number}: unknown XAM dialog {fields[2]}")
            if int(fields[1]) <= previous_hostkey:
                raise ValueError(f"line {number}: host keys must be in increasing frame order")
            previous_hostkey = int(fields[1])
        elif (fields[0] == "cvar" and len(fields) == 4) or (
            fields[0] == "audiocapture" and len(fields) == 2
        ):
            if int(fields[1]) < previous_hostkey:
                raise ValueError(f"line {number}: host keys must be in increasing frame order")
            previous_hostkey = int(fields[1])
        elif (fields[0] == "mark" and len(fields) == 2) or (
            fields[0] == "scanpoke" and len(fields) in (5, 7, 9)
        ):
            if fields[0] == "scanpoke":
                if float(fields[2]) > float(fields[3]):
                    raise ValueError(f"line {number}: empty scanpoke range")
                float(fields[4])
                if len(fields) >= 7:
                    if float(fields[5]) > float(fields[6]):
                        raise ValueError(f"line {number}: empty scanpoke step range")
                if len(fields) == 9:
                    if int(fields[7]) < 0 or int(fields[8]) < 0:
                        raise ValueError(f"line {number}: invalid scanpoke slice")
            if int(fields[1]) <= previous_hostkey:
                raise ValueError(f"line {number}: host keys must be in increasing frame order")
            previous_hostkey = int(fields[1])
        elif (fields[0] == "snapshot" and len(fields) == 3) or (
            fields[0] == "poke" and len(fields) == 4
        ):
            if fields[0] == "snapshot" and not re.fullmatch(r"[A-Za-z0-9_-]+", fields[2]):
                raise ValueError(f"line {number}: invalid snapshot name")
            if fields[0] == "poke":
                if int(fields[2], 16) >= 0x20000000:
                    raise ValueError(f"line {number}: poke outside physical memory")
                float(fields[3])
            if int(fields[1]) <= previous_hostkey:
                raise ValueError(f"line {number}: host keys must be in increasing frame order")
            previous_hostkey = int(fields[1])
        elif fields[0] == "hostclick" and len(fields) == 5:
            if fields[2] not in ("left", "right"):
                raise ValueError(f"line {number}: unknown mouse button {fields[2]}")
            if not (0 <= int(fields[3]) < 1280 and 0 <= int(fields[4]) < 720):
                raise ValueError(f"line {number}: click outside the 1280x720 title space")
            if int(fields[1]) <= previous_hostkey:
                raise ValueError(f"line {number}: host keys must be in increasing frame order")
            previous_hostkey = int(fields[1])
        elif fields[0] == "capture" and len(fields) == 3:
            if not re.fullmatch(r"[A-Za-z0-9_-]+", fields[2]):
                raise ValueError(f"line {number}: invalid capture name")
            captures.append((int(fields[1]), fields[2]))
        elif fields[0] == "stop" and len(fields) == 2:
            if stop:
                raise ValueError("scenario has multiple stop commands")
            stop = int(fields[1])
        else:
            raise ValueError(f"line {number}: invalid command")

    if previous_input < 0 or first_input != 0:
        raise ValueError("scenario must start with input frame 0")
    if not captures or any(
        frame <= 0 or (index and frame <= captures[index - 1][0])
        for index, (frame, _) in enumerate(captures)
    ):
        raise ValueError("capture frames must be positive and increasing")
    if stop <= captures[-1][0]:
        raise ValueError("stop frame must follow every capture")
    capture_names = {name for _, name in captures}
    unknown_images = image_limits.keys() - capture_names
    if unknown_images:
        raise ValueError("image expectation has no capture: " + min(unknown_images))
    unknown_race_hud = race_hud_captures - capture_names
    unknown_race_hud.update(name for group in race_hud_any_groups for name in group - capture_names)
    if unknown_race_hud:
        raise ValueError("race-HUD expectation names an unknown capture: " + min(unknown_race_hud))
    for first, second, _ in capture_mae_minimums:
        if first not in capture_names or second not in capture_names:
            raise ValueError("capture-MAE expectation names an unknown capture")
    if performance_limits and performance_limits[2] > performance_limits[3]:
        raise ValueError("simulation cadence limits are reversed")
    return (
        captures,
        stop,
        image_limits,
        performance_limits,
        distinct_presentation_min,
        simulation_time_limits,
        capture_mae_minimums,
        race_hud_captures,
        race_hud_any_groups,
    )


def ppm_payload(path: Path) -> tuple[int, int, bytes]:
    data = path.read_bytes()
    match = re.match(rb"P6\s+(\d+)\s+(\d+)\s+255\s", data)
    if not match:
        raise ValueError(f"{path}: invalid PPM")
    width, height = map(int, match.groups())
    pixels = data[match.end() :]
    if len(pixels) != width * height * 3:
        raise ValueError(f"{path}: truncated PPM")
    return width, height, pixels


def ppm_summary(path: Path) -> dict[str, Any]:
    width, height, pixels = ppm_payload(path)
    minimum, maximum = min(pixels), max(pixels)
    mean = sum(pixels) / len(pixels)
    if maximum - minimum < 4 or mean < 0.2 or mean > 254.8:
        raise RuntimeError(
            f"{path.name}: blank or degenerate capture (min={minimum}, max={maximum}, mean={mean:.2f})"
        )
    return {
        "file": str(path),
        "width": width,
        "height": height,
        "min": minimum,
        "max": maximum,
        "minimum": minimum,
        "maximum": maximum,
        "mean": round(mean, 3),
    }


def compare_capture_mae(output: Path, first: str, second: str) -> float:
    first_width, first_height, first_pixels = ppm_payload(output / f"{first}.ppm")
    second_width, second_height, second_pixels = ppm_payload(output / f"{second}.ppm")
    if (first_width, first_height) != (second_width, second_height):
        raise RuntimeError(f"capture dimensions differ: {first}, {second}")
    return sum(abs(a - b) for a, b in zip(first_pixels, second_pixels)) / len(first_pixels)


def compare_ppm_images(
    candidate_path: Path,
    baseline_path: Path,
    limits: tuple[float, float, float],
    output_json: Path | None = None,
) -> dict[str, Any]:
    """Compare candidate PPM against baseline PPM with MAE, RMSE, and different-pixel ratio gates."""
    cw, ch, cpix = ppm_payload(candidate_path)
    bw, bh, bpix = ppm_payload(baseline_path)
    if (cw, ch) != (bw, bh):
        raise RuntimeError(
            f"image dimensions differ for {candidate_path.name}: {(cw, ch)} vs {(bw, bh)}"
        )
    total_channels = len(cpix)
    total_pixels = cw * ch
    abs_sum = 0
    sq_sum = 0
    diff_pixels = 0
    for i in range(0, total_channels, 3):
        dr = abs(cpix[i] - bpix[i])
        dg = abs(cpix[i + 1] - bpix[i + 1])
        db = abs(cpix[i + 2] - bpix[i + 2])
        abs_sum += dr + dg + db
        sq_sum += dr * dr + dg * dg + db * db
        if dr > 2 or dg > 2 or db > 2:
            diff_pixels += 1
    mae = abs_sum / total_channels
    rmse = math.sqrt(sq_sum / total_channels)
    diff_ratio = diff_pixels / total_pixels
    mae_max, rmse_max, diff_ratio_max = limits
    checks = {
        "mean_absolute_error": mae <= mae_max,
        "root_mean_square_error": rmse <= rmse_max,
        "different_pixel_ratio": diff_ratio <= diff_ratio_max,
    }
    report = {
        "candidate": str(candidate_path),
        "baseline": str(baseline_path),
        "width": cw,
        "height": ch,
        "metrics": {
            "mean_absolute_error": round(mae, 6),
            "root_mean_square_error": round(rmse, 6),
            "different_pixel_ratio": round(diff_ratio, 6),
        },
        "limits": {
            "mean_absolute_error_max": mae_max,
            "root_mean_square_error_max": rmse_max,
            "different_pixel_ratio_max": diff_ratio_max,
        },
        "checks": checks,
        "passed": all(checks.values()),
    }
    if output_json is not None:
        output_json.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    return report


def race_hud_summary(path: Path) -> dict[str, float]:
    width, height, pixels = ppm_payload(path)

    def fraction(bounds: tuple[float, float, float, float], predicate: Any) -> float:
        x0, x1, y0, y1 = bounds
        matches = total = 0
        for y in range(int(height * y0), int(height * y1)):
            for x in range(int(width * x0), int(width * x1)):
                offset = (y * width + x) * 3
                red, green, blue = pixels[offset : offset + 3]
                matches += int(predicate(red, green, blue))
                total += 1
        return matches / max(1, total)

    white = lambda red, green, blue: min(red, green, blue) > 220
    pink = lambda red, green, blue: red > 170 and blue > 70 and red > green * 1.35
    result = {
        "lap_white_fraction": fraction((0.03, 0.23, 0.02, 0.14), white),
        "place_white_fraction": fraction((0.78, 0.97, 0.02, 0.14), white),
        "standings_white_fraction": fraction((0.78, 0.97, 0.15, 0.40), white),
        "standings_pink_fraction": fraction((0.78, 0.97, 0.15, 0.40), pink),
    }
    if (
        result["lap_white_fraction"] < 0.01
        or result["place_white_fraction"] < 0.01
        or max(result["standings_white_fraction"], result["standings_pink_fraction"]) < 0.01
    ):
        raise RuntimeError(f"missing FH2 race HUD in {path.name}: {result}")
    return result


def first_race_hud_summary(output: Path, names: set[str]) -> tuple[str, dict[str, float]]:
    for name in sorted(names):
        try:
            return name, race_hud_summary(output / f"{name}.ppm")
        except RuntimeError:
            pass
    raise RuntimeError(
        "missing FH2 race HUD in every alternative capture: " + ", ".join(sorted(names))
    )


def require_free_roam_capture(events: list[dict[str, Any]], name: str) -> None:
    captures = [
        event
        for event in events
        if event.get("event") == "fh2.render_test.capture" and event.get("name") == name
    ]
    if len(captures) != 1 or captures[0].get("game_mode") != "17":
        raise RuntimeError(f"capture {name} did not return to native free roam")


def load_events(path: Path) -> list[dict[str, Any]]:
    events: list[dict[str, Any]] = []
    for number, line in enumerate(path.read_text(encoding="utf-8", errors="replace").splitlines(), 1):
        line = line.strip()
        if not line:
            continue
        try:
            value = json.loads(line)
        except json.JSONDecodeError as error:
            raise ValueError(f"{path}:{number}: invalid JSONL") from error
        if not isinstance(value, dict):
            raise ValueError(f"{path}:{number}: event is not an object")
        events.append(value)
    return events


def shader_capture_summary(
    events: list[dict[str, Any]], require_zero_misses: bool
) -> dict[str, int] | None:
    summaries = [
        event for event in events if event.get("event") == "native_renderer.shader_capture.summary"
    ]
    if not summaries:
        return None
    if len(summaries) != 1:
        raise RuntimeError("shader capture did not produce exactly one summary")
    summary = {
        name: int(summaries[0][name])
        for name in ("entries", "bytes", "duplicate_callbacks", "rejected_callbacks")
    }
    if require_zero_misses and summary["entries"]:
        raise RuntimeError(f"FH2 shader pack has {summary['entries']} runtime translation misses")
    return summary


def _percentile(values: list[float], percentage: float) -> float:
    ordered = sorted(values)
    if not ordered:
        raise ValueError("capture has no usable frame samples")
    position = (len(ordered) - 1) * percentage
    lower = math.floor(position)
    upper = math.ceil(position)
    if lower == upper:
        return ordered[lower]
    weight = position - lower
    return ordered[lower] * (1.0 - weight) + ordered[upper] * weight


def _finite_nonneg(value: Any, *, column: str, row_number: int) -> float:
    try:
        parsed = float(value)
    except (TypeError, ValueError) as error:
        raise ValueError(f"row {row_number}: {column} is not numeric") from error
    if not math.isfinite(parsed) or parsed < 0:
        raise ValueError(f"row {row_number}: {column} must be a finite non-negative number")
    return parsed


def _hit_rate(hits: float, misses: float) -> float | None:
    total = hits + misses
    return round(hits * 100.0 / total, 6) if total else None


def summarize_performance(path: Path) -> dict[str, Any]:
    """Summarize a ShiftGlue per-frame .perf.csv matching summarize-performance.py's JSON schema."""
    if not path.is_file():
        raise ValueError(f"perf CSV does not exist: {path}")
    with path.open("r", encoding="utf-8-sig", newline="") as stream:
        reader = csv.DictReader(stream)
        columns = set(reader.fieldnames or ())
        missing = sorted(PERF_REQUIRED_COLUMNS - columns)
        if missing:
            raise ValueError(f"perf CSV is missing required columns: {', '.join(missing)}")

        def _group_available(group: tuple[str, ...]) -> bool:
            return set(group).issubset(columns)

        has_memexport = _group_available(PERF_MEMEXPORT_COLUMNS)
        has_resolve = _group_available(PERF_RESOLVE_READBACK_COLUMNS)
        has_xma = _group_available(PERF_XMA_STALL_COLUMNS)
        has_presentation = _group_available(PERF_PRESENTATION_COLUMNS)
        has_sim_time = _group_available(PERF_SIMULATION_TIME_COLUMNS)
        has_native_gpu = _group_available(PERF_NATIVE_GPU_TIMING_COLUMNS)

        frame_times: list[float] = []
        totals = {name: 0.0 for name in PERF_TOTAL_COLUMNS}
        memexport_totals = {name: 0.0 for name in PERF_MEMEXPORT_COLUMNS} if has_memexport else None
        resolve_totals = {name: 0.0 for name in PERF_RESOLVE_READBACK_COLUMNS} if has_resolve else None
        xma_totals = {name: 0.0 for name in PERF_XMA_STALL_COLUMNS} if has_xma else None
        pres_totals = {name: 0.0 for name in PERF_PRESENTATION_COLUMNS} if has_presentation else None
        sim_totals = {name: 0.0 for name in PERF_SIMULATION_TIME_COLUMNS} if has_sim_time else None
        gpu_totals = {name: 0.0 for name in PERF_NATIVE_GPU_TIMING_COLUMNS} if has_native_gpu else None
        sim_active_us = 0.0
        pres_delta_samples = {"guest_vblank_delta_ns": 0, "present_delta_ns": 0}

        rows = list(reader)
        if rows and None in rows[-1].values():
            rows.pop()
        for row_number, row in enumerate(rows, start=2):
            frame_time = _finite_nonneg(row["frame_time_us"], column="frame_time_us", row_number=row_number)
            if frame_time == 0:
                continue
            frame_times.append(frame_time)
            for name in PERF_TOTAL_COLUMNS:
                totals[name] += _finite_nonneg(row[name], column=name, row_number=row_number)
            if memexport_totals is not None:
                for name in PERF_MEMEXPORT_COLUMNS:
                    memexport_totals[name] += _finite_nonneg(row[name], column=name, row_number=row_number)
            if resolve_totals is not None:
                for name in PERF_RESOLVE_READBACK_COLUMNS:
                    resolve_totals[name] += _finite_nonneg(row[name], column=name, row_number=row_number)
            if xma_totals is not None:
                for name in PERF_XMA_STALL_COLUMNS:
                    xma_totals[name] += _finite_nonneg(row[name], column=name, row_number=row_number)
            if pres_totals is not None:
                for name in PERF_PRESENTATION_COLUMNS:
                    val = _finite_nonneg(row[name], column=name, row_number=row_number)
                    pres_totals[name] += val
                    if name in pres_delta_samples and val > 0:
                        pres_delta_samples[name] += 1
            if sim_totals is not None:
                sim_ns = _finite_nonneg(row["simulation_time_ns"], column="simulation_time_ns", row_number=row_number)
                sim_inv = _finite_nonneg(
                    row["simulation_delta_invalid"], column="simulation_delta_invalid", row_number=row_number
                )
                sim_totals["simulation_time_ns"] += sim_ns
                sim_totals["simulation_delta_invalid"] += sim_inv
                if sim_ns > 0:
                    sim_active_us += frame_time
            if gpu_totals is not None:
                for name in PERF_NATIVE_GPU_TIMING_COLUMNS:
                    gpu_totals[name] += _finite_nonneg(row[name], column=name, row_number=row_number)

    if len(frame_times) < 2:
        raise ValueError("perf CSV must contain at least two non-zero frame samples")

    def _norm(d: dict[str, float]) -> dict[str, int | float]:
        return {k: int(v) if v.is_integer() else v for k, v in d.items()}

    p50 = _percentile(frame_times, 0.50)
    p95 = _percentile(frame_times, 0.95)
    p99 = _percentile(frame_times, 0.99)
    duration_seconds = sum(frame_times) / 1_000_000.0
    result: dict[str, Any] = {
        "schema": PERF_SUMMARY_SCHEMA,
        "source": path.name,
        "frames": {
            "sample_count": len(frame_times),
            "measured_duration_seconds": round(duration_seconds, 6),
            "frame_time_us": {
                "median": round(p50, 3),
                "p95": round(p95, 3),
                "p99": round(p99, 3),
            },
            "derived_fps": {
                "median": round(1_000_000.0 / p50, 3),
                "one_percent_low": round(1_000_000.0 / p99, 3),
            },
            "counter_totals": _norm(totals),
            "cache_hit_rate_percent": {
                "texture": _hit_rate(totals["texture_cache_hits"], totals["texture_cache_misses"]),
                "pipeline": _hit_rate(totals["pipeline_cache_hits"], totals["pipeline_cache_misses"]),
            },
        },
    }
    if memexport_totals is not None:
        result["memexport_counters"] = _norm(memexport_totals)
    if resolve_totals is not None:
        result["resolve_readback_counters"] = _norm(resolve_totals)
    if xma_totals is not None:
        result["xma_stall_counters"] = _norm(xma_totals)
    if pres_totals is not None:
        counters = _norm(pres_totals)
        result["presentation"] = {
            "counters": counters,
            "cadence_hz": {
                "guest_vblank": round(counters["guest_vblank_count"] / duration_seconds, 3),
                "simulation_tick": round(counters["simulation_tick_count"] / duration_seconds, 3),
                "source_frame": round(counters["source_frame_count"] / duration_seconds, 3),
                "present": round(counters["present_count"] / duration_seconds, 3),
            },
            "mean_delta_ms": {
                "guest_vblank": round(
                    counters["guest_vblank_delta_ns"]
                    / max(1, pres_delta_samples["guest_vblank_delta_ns"])
                    / 1_000_000.0,
                    3,
                ),
                "present": round(
                    counters["present_delta_ns"]
                    / max(1, pres_delta_samples["present_delta_ns"])
                    / 1_000_000.0,
                    3,
                ),
            },
        }
        if sim_totals is not None:
            sim_ns = int(sim_totals["simulation_time_ns"])
            active_wall_seconds = sim_active_us / 1_000_000.0
            result["presentation"]["simulation_time"] = {
                "seconds": round(sim_ns / 1_000_000_000.0, 6),
                "active_wall_seconds": round(active_wall_seconds, 6),
                "wall_time_ratio": round(
                    sim_ns / 1_000_000_000.0 / max(active_wall_seconds, 1e-9), 6
                ),
                "mean_update_ms": round(
                    sim_ns / max(1, counters["simulation_tick_count"]) / 1_000_000.0, 6
                ),
                "invalid_deltas": int(sim_totals["simulation_delta_invalid"]),
            }
    if gpu_totals is not None:
        result["native_gpu_timing"] = _norm(gpu_totals)
    return result


def parse_pass_families(runtime_slice: str) -> list[dict[str, Any]]:
    by_id: dict[str, dict[str, Any]] = {}
    for match in PASS_FAMILY.finditer(runtime_slice):
        family = {
            key: (
                value or None
                if key in {"family", "attachment", "first_family", "first_draw", "copy"}
                else int(value) if value is not None else None
            )
            for key, value in match.groupdict().items()
        }
        previous = by_id.get(family["family"])
        if previous is None or family["samples"] >= previous["samples"]:
            by_id[family["family"]] = family
    return sorted(by_id.values(), key=lambda f: f["total_ns"], reverse=True)


def evaluate_performance_gates(
    performance: dict[str, Any] | None,
    performance_limits: tuple[float, float, float, float] | None,
    distinct_presentation_min: float | None,
    simulation_time_limits: tuple[float, float, int] | None,
    *,
    null_gpu: bool = False,
    no_performance_gate: bool = False,
) -> None:
    if no_performance_gate:
        return
    if performance_limits and not null_gpu:
        if not performance:
            raise RuntimeError("missing performance summary for performance gate")
        median_max, present_min, simulation_min, simulation_max = performance_limits
        median = performance["frames"]["frame_time_us"]["median"]
        cadence = performance["presentation"]["cadence_hz"]
        present = cadence["present"]
        simulation_tick = cadence["simulation_tick"]
        if median > median_max:
            raise RuntimeError(f"median frame time {median} us exceeds {median_max}")
        if present < present_min:
            raise RuntimeError(f"present cadence {present} Hz is below {present_min}")
        if not simulation_min <= simulation_tick <= simulation_max:
            raise RuntimeError(
                f"simulation cadence {simulation_tick} Hz is outside "
                f"{simulation_min}..{simulation_max}"
            )
    if distinct_presentation_min is not None:
        presentation = (performance or {}).get("presentation")
        if not presentation:
            raise RuntimeError("missing presentation telemetry")
        counters = presentation["counters"]
        distinct_count = max(0, counters["present_count"] - counters["duplicate_present_count"])
        duration = performance["frames"]["measured_duration_seconds"]
        distinct_hz = distinct_count / duration
        if distinct_hz < distinct_presentation_min:
            raise RuntimeError(
                f"distinct presentation cadence {distinct_hz:.3f} Hz is below "
                f"{distinct_presentation_min}"
            )
    if simulation_time_limits is not None:
        simulation_time = (performance or {}).get("presentation", {}).get("simulation_time")
        if not simulation_time:
            raise RuntimeError("missing title simulation-time telemetry")
        minimum_ratio, maximum_ratio, maximum_invalid = simulation_time_limits
        ratio = simulation_time["wall_time_ratio"]
        invalid = simulation_time["invalid_deltas"]
        if not minimum_ratio <= ratio <= maximum_ratio:
            raise RuntimeError(
                f"title simulation-time ratio {ratio} is outside {minimum_ratio}..{maximum_ratio}"
            )
        if invalid > maximum_invalid:
            raise RuntimeError(
                f"invalid title simulation deltas {invalid} exceed {maximum_invalid}"
            )


def run(args: argparse.Namespace) -> dict[str, Any]:
    repo_root = Path(__file__).resolve().parents[1]
    scenario = args.scenario.resolve()
    scenario_text = scenario.read_text(encoding="utf-8")
    scenario_lines = scenario_text.splitlines()
    state_root = args.state_root.resolve()

    (
        captures,
        stop,
        image_limits,
        performance_limits,
        distinct_presentation_min,
        simulation_time_limits,
        capture_mae_minimums,
        race_hud_captures,
        race_hud_any_groups,
    ) = parse_scenario(scenario)

    if args.null_gpu and (args.baseline_dir or args.record_baseline):
        raise ValueError("--null-gpu runs have no images to compare or record")
    if args.null_gpu:
        image_limits = {}
    require_image_reference(image_limits, args.baseline_dir, args.record_baseline)
    if args.require_zero_shader_misses and not (args.shader_pack and args.shader_capture_dir):
        raise ValueError("--require-zero-shader-misses requires --shader-pack and --shader-capture-dir")
    if args.disc_shader_corpus_dir and not args.shader_capture_dir:
        raise ValueError("--disc-shader-corpus-dir requires --shader-capture-dir")
    disc_shader_corpus_dir = (
        resolve_disc_shader_corpus(args.disc_shader_corpus_dir)
        if args.disc_shader_corpus_dir
        else None
    )

    user_seed = state_root / "user" if (state_root / "user").is_dir() else state_root
    profiles = list(user_seed.glob("**/ForzaProfile/ForzaProfile"))
    if not profiles and not args.fresh_profile:
        raise ValueError(f"no FH2 profile below {user_seed}")

    if args.build_directory:
        build_dir = args.build_directory.resolve()
    else:
        preset = "win-amd64-" + (args.configuration or "Release").lower()
        build_dir = (repo_root / "out" / "build" / preset).resolve()

    exe = build_dir / ("lavender_shift.exe" if sys.platform == "win32" else "lavender_shift")
    if not exe.is_file():
        raise RuntimeError(f"missing executable: {exe}")

    disc_arg = args.disc_root or args.game_root
    disc = (disc_arg or (repo_root / ".local" / "game" / "disc")).resolve()
    update = (args.update_root or (repo_root / ".local" / "game" / "update")).resolve()
    if not disc.is_dir() or not update.is_dir():
        raise RuntimeError(f"missing FH2 disc/update dirs: {disc}, {update}")

    output = (
        args.output.resolve()
        if args.output
        else (
            repo_root
            / ".local"
            / "native-renderer"
            / "automated"
            / f"{scenario.stem}-{datetime.now(timezone.utc):%Y%m%dT%H%M%SZ}"
        ).resolve()
    )
    if output.exists():
        raise RuntimeError(f"refusing to reuse existing output directory: {output}")

    run_state_root = output.with_name(f"{output.name}.state")
    if run_state_root.exists():
        raise RuntimeError(f"refusing stale isolated state directory: {run_state_root}")

    user_root = prepare_isolated_state(state_root, run_state_root)

    seeded_vulkan_shader_storage = (
        seed_vulkan_shader_storage(state_root, run_state_root)
        if args.seed_vulkan_shader_storage
        else []
    )
    staged_shader_packs = [
        stage_shader_pack(pack, run_state_root) for pack in (args.shader_pack or [])
    ]
    staged_shader_pack = staged_shader_packs[0] if staged_shader_packs else None

    logs_dir = user_root / "logs"
    logs_dir.mkdir(parents=True, exist_ok=True)
    previous_logs = set(logs_dir.glob("*.jsonl"))
    runtime_log = logs_dir / "runtime.log"
    runtime_offset = runtime_log.stat().st_size if runtime_log.exists() else 0

    aot_xpso = user_root / "cache" / "shaders" / "shareable" / f"{FH2_TITLE_ID:08X}.fbo.aot.xpso"
    if (
        sys.platform == "win32"
        and not args.null_gpu
        and not args.shader_capture_dir
        and not args.disc_shader_corpus_dir
        and not aot_xpso.is_file()
    ):
        prep = repo_root / "tools" / "prepare_shaders.ps1"
        if prep.is_file():
            subprocess.run(
                [
                    "powershell",
                    "-NoProfile",
                    "-ExecutionPolicy",
                    "Bypass",
                    "-File",
                    str(prep),
                    "-UserRoot",
                    str(user_root),
                ],
                cwd=str(repo_root),
                check=False,
            )

    game_arguments = list(args.game_argument)
    perf_csv_path = logs_dir / f"{scenario.stem}.perf.csv"
    has_perf_csv_arg = any(a.startswith("--perf_log_csv=") for a in game_arguments)
    if has_perf_csv_arg:
        for a in game_arguments:
            if a.startswith("--perf_log_csv="):
                perf_csv_path = Path(a.split("=", 1)[1])

    gpu_backend = "null" if args.null_gpu else "vulkan"
    cmd_args = [
        f"--game_data_root={disc}",
        f"--update_data_root={update}",
        f"--user_data_root={user_root}",
        "--xex_apply_patches=true",
        f"--gpu_backend={gpu_backend}",
        "--xam_xstudio_request_unsupported=true",
        "--gpu_read_pointer_publish_dwords=1024",
        f"--log_file={runtime_log}",
        f"--fh2_render_test_script={scenario}",
        f"--fh2_render_test_output={output}",
    ]
    if not has_perf_csv_arg:
        cmd_args.append(f"--perf_log_csv={perf_csv_path}")
    if not any("lavender_skip_intro_movies" in a for a in game_arguments):
        cmd_args.append(
            f"--lavender_skip_intro_movies={'false' if args.include_opening_movies else 'true'}"
        )
    if args.collect_pass_inventory:
        cmd_args.append("--pinyon_shift_fh1_gpu_corpus=true")
    if args.host_cpus:
        cmd_args.append(f"--host_cpu_simulation={args.host_cpus}")
    cmd_args.extend(game_arguments)

    if args.nsight_gpu_trace:
        if not args.nsight_output_dir:
            raise ValueError("--nsight-output-dir is required with --nsight-gpu-trace")
        nsight_out = args.nsight_output_dir.resolve()
        nsight_out.mkdir(parents=True, exist_ok=True)
        cmd = [
            str(args.nsight_gpu_trace.resolve()),
            "--activity",
            "GPU Trace Profiler",
            "--exe",
            str(exe),
            "--dir",
            str(build_dir),
            "--args",
            " ".join(cmd_args),
            "--start-after-frames",
            str(args.nsight_start_after_frames),
            "--limit-to-frames",
            str(args.nsight_frames),
            "--auto-export",
            "--output-dir",
            str(nsight_out),
        ]
    else:
        cmd = [str(exe), *cmd_args]

    env = dict(os.environ)
    env["LAVENDER_SHIFT_FH2_RENDER_TEST_SCRIPT"] = str(scenario)
    env["LAVENDER_SHIFT_FH2_RENDER_TEST_OUTPUT"] = str(output)
    if args.hidden:
        env["REX_WINDOW_HIDDEN"] = "1"
    else:
        env.pop("REX_WINDOW_HIDDEN", None)
    if args.shader_capture_dir:
        env["LAVENDER_SHIFT_NATIVE_SHADER_CAPTURE_DIR"] = str(args.shader_capture_dir.resolve())
    if disc_shader_corpus_dir:
        env["PINYON_SHIFT_FH1_DISC_SHADER_CORPUS_DIR"] = str(disc_shader_corpus_dir)
        env["LAVENDER_SHIFT_FH2_DISC_SHADER_CORPUS_DIR"] = str(disc_shader_corpus_dir)

    source_revision = {
        name: git_revision(path)
        for name, path in (
            ("commit", repo_root),
            ("sdk", repo_root / "thirdparty" / "shiftglue-sdk"),
        )
    }
    build = build_provenance(build_dir, args.configuration)
    timeout = args.timeout or max(240, stop // 30 + 180)

    print(f"[run-fh2] Launching: {' '.join(cmd)}", file=sys.stderr)
    with LowSpecSimulation(args) as simulation:
        proc = subprocess.run(
            cmd,
            cwd=str(build_dir),
            capture_output=True,
            text=True,
            timeout=timeout + 30,
            env=env,
            check=False,
        )
    if proc.returncode != 0:
        raise RuntimeError(
            f"FH2 render test failed (exit {proc.returncode}):\n"
            f"STDOUT:\n{proc.stdout}\nSTDERR:\n{proc.stderr}"
        )

    new_logs = sorted(set(logs_dir.glob("*.jsonl")) - previous_logs)
    if len(new_logs) != 1:
        raise RuntimeError(f"expected one new JSONL session log in {logs_dir}, found {len(new_logs)}")
    event_log = new_logs[0]
    events = load_events(event_log)
    failures = [
        e
        for e in events
        if str(e.get("event", "")).endswith(".failure")
        or str(e.get("event", "")) in {"process.crash", "device.lost"}
    ]
    if failures:
        raise RuntimeError(f"render test diagnostic failure: {failures[0]}")

    for line in scenario_lines:
        if line.strip().startswith("# expect-freeroam-return "):
            require_free_roam_capture(events, line.split()[2])

    shader_capture = shader_capture_summary(events, args.require_zero_shader_misses)

    by_name: dict[str, list[dict[str, Any]]] = {}
    for ev in events:
        by_name.setdefault(str(ev.get("event", "")), []).append(ev)
    configured = by_name.get("fh2.render_test.configured", [])
    completed = by_name.get("fh2.render_test.complete", [])
    captured_events = by_name.get("fh2.render_test.capture", [])
    if len(configured) != 1 or len(completed) != 1:
        raise RuntimeError("FH2 render test did not configure and complete cleanly")
    if completed[0].get("captures") != str(len(captures)):
        raise RuntimeError("render test completed with missing captures")
    if len(captured_events) != len(captures):
        raise RuntimeError(f"expected {len(captures)} captures, got {len(captured_events)}")
    expected_captures = {(str(frame), name) for frame, name in captures}
    observed_captures = {(str(ev.get("frame")), str(ev.get("name"))) for ev in captured_events}
    if observed_captures != expected_captures:
        raise RuntimeError("capture events do not match requested frames and names")

    runtime_slice = ""
    if runtime_log.is_file():
        with runtime_log.open("rb") as stream:
            stream.seek(runtime_offset)
            runtime_slice = stream.read().decode("utf-8", errors="replace")
    elif (build_dir / "rexglue.log").is_file():
        runtime_slice = (build_dir / "rexglue.log").read_text(encoding="utf-8", errors="replace")
    lowered = runtime_slice.lower()
    forbidden = (
        "device_removed",
        "device_hung",
        "device_reset",
        "device removed",
        "device_lost",
        "vk_error_device_lost",
        "pipeline creation failed",
        "resource state warning",
        "[critical] [gpu]",
        "[error] [gpu]",
    )
    hit = next((bad for bad in forbidden if bad in lowered), None)
    if hit:
        raise RuntimeError(f"runtime log contains GPU failure: {hit}")

    pass_families = parse_pass_families(runtime_slice)

    captured_by_key = {(str(e.get("frame")), str(e.get("name"))): e for e in captured_events}
    image_results: list[dict[str, Any]] = []
    headless = bool(args.null_gpu)
    for frame, name in captures:
        ev = captured_by_key[(str(frame), name)]
        if headless:
            info: dict[str, Any] = {"name": name, "image": None}
        else:
            info = ppm_summary(output / f"{name}.ppm")
            info["name"] = name
        info["frame"] = frame
        if "trigger_source_frame" in ev and str(ev["trigger_source_frame"]).isdigit():
            info["trigger_source_frame"] = int(ev["trigger_source_frame"])
        info["game_mode"] = int(ev.get("game_mode", "0"))
        if ev.get("vehicle_pose_valid") == "1":
            info["vehicle_pose"] = {ax: float(ev[f"vehicle_{ax}"]) for ax in ("x", "y", "z")}
        image_results.append(info)

    capture_mae: list[dict[str, Any]] = []
    if headless:
        capture_mae_minimums = []
        race_hud_captures = set()
        race_hud_any_groups = []
    for first, second, minimum in capture_mae_minimums:
        actual = compare_capture_mae(output, first, second)
        if actual < minimum:
            raise RuntimeError(
                f"captures {first} and {second} differ by only {actual:.3f} MAE "
                f"(minimum {minimum:.3f})"
            )
        capture_mae.append({"first": first, "second": second, "minimum": minimum, "actual": actual})

    race_hud = {name: race_hud_summary(output / f"{name}.ppm") for name in sorted(race_hud_captures)}
    for names in race_hud_any_groups:
        hud_name, hud_summary = first_race_hud_summary(output, names)
        race_hud[hud_name] = hud_summary

    # Locate and summarize per-frame perf CSV.
    resolved_perf_csv: Path | None = None
    for cand in (perf_csv_path, event_log.with_suffix(".perf.csv")):
        if cand.is_file():
            resolved_perf_csv = cand
            break
    if resolved_perf_csv is None:
        perf_files = sorted(logs_dir.glob("*.perf.csv"))
        if perf_files:
            resolved_perf_csv = perf_files[-1]

    performance: dict[str, Any] | None = None
    if resolved_perf_csv is not None:
        try:
            performance = summarize_performance(resolved_perf_csv)
        except ValueError:
            if not args.no_performance_gate and (
                performance_limits or distinct_presentation_min is not None or simulation_time_limits
            ):
                raise

    evaluate_performance_gates(
        performance,
        performance_limits,
        distinct_presentation_min,
        simulation_time_limits,
        null_gpu=args.null_gpu,
        no_performance_gate=args.no_performance_gate,
    )

    comparisons: list[dict[str, Any]] = []
    if args.baseline_dir:
        baseline_dir = args.baseline_dir.resolve()
        comparison_names = image_limits or {name: DEFAULT_IMAGE_LIMITS for _, name in captures}
        for name, limits in comparison_names.items():
            comparison_path = output / f"{name}.comparison.json"
            report = compare_ppm_images(
                output / f"{name}.ppm",
                baseline_dir / f"{name}.ppm",
                limits,
                comparison_path,
            )
            comparisons.append(report)
            if not report["passed"]:
                failed = [key for key, passed in report["checks"].items() if not passed]
                raise RuntimeError(f"image regression for {name}: {', '.join(failed)}")

    pose_comparisons: list[dict[str, Any]] = []
    if args.pose_baseline_result:
        baseline_result = json.loads(args.pose_baseline_result.read_text(encoding="utf-8"))
        pose_comparisons = compare_vehicle_poses(
            image_results,
            baseline_result.get("captures", []),
            args.pose_distance_max,
        )

    result: dict[str, Any] = {
        "schema": SCHEMA,
        "result": "pass",
        "scenario": str(scenario),
        "state_root": str(run_state_root),
        "user_root": str(user_root),
        "session": events[0].get("session") if events else None,
        "event_log": str(event_log),
        "performance_log": str(resolved_perf_csv) if resolved_perf_csv else None,
        "captures": image_results,
        "fh2_pass_families": pass_families,
        "pass_inventory_enabled": bool(args.collect_pass_inventory),
        "shader_capture_dir": (
            str(args.shader_capture_dir.resolve()) if args.shader_capture_dir else None
        ),
        "disc_shader_corpus_dir": (
            str(disc_shader_corpus_dir) if disc_shader_corpus_dir else None
        ),
        "shader_pack": str(staged_shader_pack) if staged_shader_pack else None,
        "shader_packs": [str(path) for path in staged_shader_packs],
        "shader_capture": shader_capture,
        "seeded_vulkan_shader_storage": seeded_vulkan_shader_storage,
        "opening_movies_included": bool(args.include_opening_movies),
        "performance": performance,
        "low_spec_simulation": simulation.summary(),
        "game_arguments": game_arguments,
        "source_revision": source_revision,
        "build": build,
        "config": run_config(run_state_root),
        "comparisons": comparisons,
        "vehicle_pose_comparisons": pose_comparisons,
        "capture_mae": capture_mae,
        "race_hud": race_hud,
        "automation": (
            "fh2_wall_time_script" if "# clock-hz " in scenario_text else "fh2_guest_output_frame_script"
        ),
        "human_input": False,
        "computer_use": False,
    }
    (output / "result.json").write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
    return result


def build_arg_parser() -> argparse.ArgumentParser:
    ap = argparse.ArgumentParser(description="Run a deterministic FH2 renderer scenario.")
    ap.add_argument("scenario", type=Path)
    ap.add_argument("--state-root", type=Path, required=True)
    ap.add_argument("--output", type=Path)
    ap.add_argument("--baseline-dir", type=Path)
    ap.add_argument("--record-baseline", action="store_true")
    ap.add_argument(
        "--fresh-profile",
        action="store_true",
        help="allow a seed without an FH2 profile (the new-player opening)",
    )
    ap.add_argument("--pose-baseline-result", type=Path)
    ap.add_argument("--pose-distance-max", type=float, default=1.25)
    ap.add_argument("--collect-pass-inventory", action="store_true")
    ap.add_argument("--shader-capture-dir", type=Path)
    ap.add_argument("--disc-shader-corpus-dir", type=Path)
    ap.add_argument("--shader-pack", type=Path, action="append", help="stage this pack (repeatable)")
    ap.add_argument(
        "--seed-vulkan-shader-storage",
        action="store_true",
        help="copy the seed's Vulkan shader/pipeline storage and persisted driver cache into the run",
    )
    ap.add_argument("--require-zero-shader-misses", action="store_true")
    ap.add_argument("--include-opening-movies", action="store_true")
    ap.add_argument(
        "--null-gpu",
        action="store_true",
        help="run on the null GPU backend: guest GPU packets only, no images",
    )
    ap.add_argument("--timeout", type=int)
    ap.add_argument(
        "--nsight-gpu-trace",
        type=Path,
        metavar="NGFX",
        help="trace frames with Nsight Graphics GPU Trace (path to ngfx.exe)",
    )
    ap.add_argument("--nsight-output-dir", type=Path, help="where the GPU trace goes")
    ap.add_argument("--nsight-start-after-frames", type=int, default=0)
    ap.add_argument("--nsight-frames", type=int, default=1)
    ap.add_argument("--configuration", choices=("Release", "RelWithDebInfo"))
    ap.add_argument(
        "--hidden",
        action="store_true",
        help="hide the window; sets REX_WINDOW_HIDDEN=1",
    )
    ap.add_argument("--disc-root", type=Path)
    ap.add_argument("--game-root", type=Path, help="alias for --disc-root")
    ap.add_argument("--update-root", type=Path)
    ap.add_argument("--build-directory", type=Path)
    ap.add_argument("--game-argument", action="append", default=[])
    ap.add_argument(
        "--no-performance-gate",
        action="store_true",
        help="do not fail the run on frame-time or simulation-time limits",
    )
    ap.add_argument("--host-cpus", metavar="LIST")
    ap.add_argument("--sibling-load", metavar="LIST")
    ap.add_argument("--vram-balloon-gb", type=float)
    return ap


def main() -> int:
    ap = build_arg_parser()
    args = ap.parse_args()
    try:
        res = run(args)
    except (OSError, ValueError, RuntimeError, subprocess.SubprocessError) as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1
    print(json.dumps(res, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
