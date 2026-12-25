#!/usr/bin/env python3
"""Thin wrapper delegating to shift-engine/tools/re/runtime-parity-analyzer.py with --game fh2."""
import os
import subprocess
import sys
from pathlib import Path

SHIFT_ENGINE_TOOL = (
    Path(__file__).resolve().parents[3]
    / "shift-engine"
    / "tools"
    / "re"
    / "runtime-parity-analyzer.py"
)


def main() -> int:
    if not SHIFT_ENGINE_TOOL.is_file():
        sys.stderr.write(f"error: missing shared tool: {SHIFT_ENGINE_TOOL}\n")
        return 2
    argv = list(sys.argv[1:])
    if "--game" not in argv:
        argv = ["--game", "fh2", *argv]
    return subprocess.call([sys.executable, "-B", str(SHIFT_ENGINE_TOOL), *argv], env=os.environ)


if __name__ == "__main__":
    raise SystemExit(main())
