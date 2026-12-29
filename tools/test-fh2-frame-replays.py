#!/usr/bin/env python3
"""Replay every FH2 frame dump in a directory against its golden replay.

Wired to tools/frame-replay.py: each `*.fh2frame` (or legacy `*.fh1frame`)
needs a `<dump>.native.golden.bin` from a known-good build (`--write-golden`
records them). Dumps are local (they hold guest memory) and are not committed.
"""

from __future__ import annotations

import argparse
import importlib.util
import json
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def load_frame_replay():
    path = Path(__file__).with_name("frame-replay.py")
    spec = importlib.util.spec_from_file_location("frame_replay", path)
    module = importlib.util.module_from_spec(spec)
    assert spec.loader is not None
    spec.loader.exec_module(module)
    return module


def count_differing_words(actual: bytes, expected: bytes) -> int:
    if len(actual) != len(expected):
        return max(len(actual), len(expected)) // 4
    count = len(actual) // 4
    a_words = struct.unpack(f"<{count}I", actual[: count * 4])
    e_words = struct.unpack(f"<{count}I", expected[: count * 4])
    return sum(1 for a, e in zip(a_words, e_words) if a != e)


def find_dumps(directory: Path) -> list[Path]:
    dumps = list(directory.glob("*.fh2frame")) + list(directory.glob("*.fh1frame"))
    return sorted(set(dumps))


def run_one(
    frame_replay,
    dump: Path,
    work_root: Path,
    shader_dirs: list[Path],
    cvars: list[str],
    build_dir: Path,
    timeout: int,
    root: Path,
    write_golden: bool,
    max_differing_words: int = 0,
) -> dict:
    label = dump.stem
    result = frame_replay.replay(
        dump,
        work_root,
        label,
        shader_dirs,
        cvars,
        build_dir,
        timeout,
        root,
    )
    work = (work_root / label).resolve()
    replay_bin = work / f"{dump.name}.replay.bin"
    if not replay_bin.is_file():
        return {**result, "failure": f"missing replay binary: {replay_bin}"}
    actual = replay_bin.read_bytes()
    golden_path = Path(f"{dump}.native.golden.bin")
    if write_golden:
        golden_path.write_bytes(actual)
        result["golden_written"] = str(golden_path)
        result["golden_differing_words"] = 0
        return result
    if not golden_path.is_file():
        return {**result, "failure": f"no golden replay: {golden_path.name}"}
    expected = golden_path.read_bytes()
    differing = count_differing_words(actual, expected)
    result["golden_differing_words"] = differing
    if differing > max_differing_words:
        result["failure"] = (
            f"golden mismatch: {differing} differing words (max {max_differing_words})"
        )
    return result


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("directory", type=Path)
    parser.add_argument("--root", type=Path, default=ROOT)
    parser.add_argument("--work", type=Path, default=Path(".local/replay/fh2-suite"))
    parser.add_argument("--configuration", default="Release")
    parser.add_argument("--build-directory", type=Path)
    parser.add_argument("--shaders", type=Path, action="append", default=[])
    parser.add_argument(
        "--game-argument",
        action="append",
        default=[],
        help="passed to the game, such as --gpu_backend=vulkan",
    )
    parser.add_argument("--timeout", type=int, default=300)
    parser.add_argument("--max-differing-words", type=int, default=0)
    parser.add_argument("--write-golden", action="store_true")
    args = parser.parse_args(argv)

    root = args.root.resolve()
    build_dir = (
        args.build_directory.resolve()
        if args.build_directory
        else (root / "out" / "build" / f"win-amd64-{args.configuration.lower()}").resolve()
    )
    dumps = find_dumps(args.directory)
    if not dumps:
        print(f"error: no frame dumps (*.fh2frame / *.fh1frame) in {args.directory}", file=sys.stderr)
        return 1

    frame_replay = load_frame_replay()
    shader_dirs = [p.resolve() for p in args.shaders]
    failures = 0
    for dump in dumps:
        try:
            result = run_one(
                frame_replay,
                dump,
                args.work,
                shader_dirs,
                list(args.game_argument),
                build_dir,
                args.timeout,
                root,
                args.write_golden,
                args.max_differing_words,
            )
        except (OSError, ValueError, RuntimeError) as error:
            result = {"failure": str(error)}
        failures += "failure" in result
        print(json.dumps({"dump": dump.name, **result}, default=str))
    print(f"{len(dumps) - failures}/{len(dumps)} frame replays passed")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
