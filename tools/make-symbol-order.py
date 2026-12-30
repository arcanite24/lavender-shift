#!/usr/bin/env python3
"""Write an lld symbol ordering file for the generated FH2 game code (NN-1.9).

usage: make-symbol-order.py <probe summary.json> <output.txt>

The summary is the JSON from a probe build's route (built with
LAVENDER_SHIFT_RECOMP_PROBE=ON and config/lavender_shift_probe_manifest.toml)
mapping guest function addresses to entry counts (`calls`). Functions the route
entered come first, the most-called first, so hot recompiled code shares as few
pages as possible; lld places every unlisted section after them, putting
never-entered functions last. Pass the resulting file to CMake via
-DLAVENDER_SHIFT_SYMBOL_ORDER_FILE=<output.txt>. Only symbol names are written.
"""
from __future__ import annotations

import json
import sys
from pathlib import Path


def main() -> int:
    if len(sys.argv) != 3:
        print(__doc__, file=sys.stderr)
        return 2
    summary = json.loads(Path(sys.argv[1]).read_text(encoding="utf-8"))
    calls = summary["calls"]
    order = sorted(calls.items(), key=lambda item: (-int(item[1]), item[0]))
    lines = [f"__imp__sub_{address.upper()}" for address, count in order if int(count) > 0]
    Path(sys.argv[2]).write_text("\n".join(lines) + "\n", encoding="utf-8")
    print(f"{len(lines)} functions ordered")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
