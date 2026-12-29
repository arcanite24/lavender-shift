#!/usr/bin/env python3
"""Archive one completed FH2 render-test session by full ID, never by PID alone."""

from __future__ import annotations

import argparse
import json
import shutil
from pathlib import Path

CONFIGURED_EVENTS = ("fh2.render_test.configured", "fh1.render_test.configured")
FAILURE_EVENTS = ("fh2.render_test.failure", "fh1.render_test.failure")
COMPLETE_EVENTS = ("fh2.render_test.complete", "fh1.render_test.complete")


def collect(state: Path, session: str, output: Path) -> None:
    if Path(session).name != session or "/" in session or "\\" in session:
        raise ValueError("Session must be a filename stem")
    log = state / "logs" / f"{session}.jsonl"
    events = [json.loads(line) for line in log.read_text(encoding="utf-8").splitlines() if line]
    if not events or any(e.get("session") != session for e in events):
        raise ValueError("Event session identity mismatch")
    configured = [e for e in events if e.get("event") in CONFIGURED_EVENTS]
    if len(configured) != 1 or Path(configured[0]["output"]).resolve() != output.resolve():
        raise ValueError("Render-test output identity mismatch")
    if any(e.get("event") in FAILURE_EVENTS for e in events):
        raise ValueError("Render test reported failure")
    if not any(e.get("event") in COMPLETE_EVENTS for e in events):
        raise ValueError("Render test has not completed")
    csv_path = log.with_suffix(".perf.csv")
    if not csv_path.is_file():
        raise ValueError("Session CSV is missing")
    output.mkdir(parents=True, exist_ok=True)
    shutil.copy2(log, output / "events.jsonl")
    shutil.copy2(csv_path, output / "perf.csv")
    (output / "session.txt").write_text(session + "\n", encoding="utf-8")


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("state", type=Path)
    parser.add_argument("session")
    parser.add_argument("output", type=Path)
    args = parser.parse_args(argv)
    collect(args.state, args.session, args.output)
    print(f"Collected completed session {args.session}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
