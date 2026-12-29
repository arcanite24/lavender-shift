#!/usr/bin/env python3
"""Automated Zero-Xenos full-lifecycle certification verifier (+ negative controls) for Lavender Shift.

Evaluates any run-fh2-render-test.py output directory against strict Zero-Xenos
gates across 100% of frames:
  - result.json: result == "pass"
  - *.perf.csv:  draw_calls, vertices_processed, gpu_renderings,
                 gpu_memory_allocations, resolve_readback_requests,
                 fh1_surface_count, d3d_census_visible_draws,
                 d3d_census_fallback_draws == 0 on EVERY row
  - *.jsonl:     perf.hitch events have xenos_gpu_ms == 0.0
  - runtime.log: zero PM4_DRAW_INDX_2 hits, zero unhandled crash/fault lines,
                 every UI4 passive/elide line has submitted=0 (and >=1 elided>0 on UI runs)

Usage:
  python tools/verify-zero-xenos-lifecycle.py --self-test
  python tools/verify-zero-xenos-lifecycle.py --check-dir <run_output_dir>
  python tools/verify-zero-xenos-lifecycle.py --run-lifecycle ^
    --state-root .local/render-seeds/fh2-freeroam ^
    --out-dir .local/parity-work/zero_xenos_cert ^
    --suites freeroam,hud,showroom,xenos_bisect_nc
"""

from __future__ import annotations

import argparse
import csv
import json
import re
import shutil
import subprocess
import sys
import tempfile
from dataclasses import dataclass
from datetime import datetime, timezone
from pathlib import Path
from typing import Any

ZERO_PERF_COLUMNS: tuple[str, ...] = (
    "draw_calls",
    "vertices_processed",
    "gpu_renderings",
    "gpu_memory_allocations",
    "resolve_readback_requests",
    "fh1_surface_count",
    "d3d_census_visible_draws",
    "d3d_census_fallback_draws",
)

# Match both Lavender Shift's graphics_hooks.cpp log line and H1's Ui4Elide line.
UI4_ELIDE_PATTERNS: tuple[re.Pattern[str], ...] = (
    re.compile(
        r"UI4 passive/elide stats frame=(\d+): cmds=\d+ elide=\d+ elided=(\d+) submitted=(\d+)"
    ),
    re.compile(r"Ui4Elide \(frame=(\d+)\): elided=(\d+) submitted=(\d+)"),
)
CRASH_RE = re.compile(
    r"(Unhandled exception|ACCESS_VIOLATION|Segmentation fault|ASSERT FAILED|Guest access violation)",
    re.IGNORECASE,
)


@dataclass(frozen=True)
class LifecycleSuite:
    name: str
    scenario_rel: str
    include_opening_movies: bool = False
    expect_ui4_elide: bool = True
    expect_xenos_nonzero: bool = False
    extra_args: tuple[str, ...] = ()
    timeout_sec: int = 300


DEFAULT_NATIVE_ARGS: tuple[str, ...] = (
    "--lavender_native_renderer=native",
    "--lavender_native_renderer_quality=4",
    "--lavender_native_renderer_bypass_stage=4",
    "--lavender_ui4_passive_capture=true",
    "--lavender_ui4_native_elide=true",
)

DEFAULT_XENOS_BISECT_ARGS: tuple[str, ...] = (
    "--lavender_native_renderer=xenos",
)


def build_lifecycle_suites(repo_root: Path) -> dict[str, LifecycleSuite]:
    fmv_scenario = repo_root / "config/render-tests/fh2-fmv.fh2test"
    bisect_rel = (
        "config/render-tests/fh2-fmv.fh2test"
        if fmv_scenario.is_file()
        else "config/render-tests/parity/suite_01_freeroam_cameras.fh2test"
    )
    suites = [
        LifecycleSuite("freeroam", "config/render-tests/parity/suite_01_freeroam_cameras.fh2test"),
        LifecycleSuite("festival_hub", "config/render-tests/parity/suite_02_festival_hub_tod.fh2test"),
        LifecycleSuite("biomes", "config/render-tests/parity/suite_03_biomes_tod.fh2test"),
        LifecycleSuite("race", "config/render-tests/parity/suite_04_race_parity.fh2test", timeout_sec=360),
        LifecycleSuite("hud", "config/render-tests/parity/suite_05_stage4_hud.fh2test"),
        LifecycleSuite("showroom", "config/render-tests/parity/suite_06_showroom_hub.fh2test", timeout_sec=360),
        LifecycleSuite("audio", "config/render-tests/parity/suite_07_audio_parity.fh2test", timeout_sec=360),
        LifecycleSuite(
            "xenos_bisect_nc",
            bisect_rel,
            include_opening_movies=fmv_scenario.is_file(),
            expect_ui4_elide=False,
            expect_xenos_nonzero=True,
            extra_args=DEFAULT_XENOS_BISECT_ARGS,
            timeout_sec=240,
        ),
    ]
    if fmv_scenario.is_file():
        suites.insert(
            0,
            LifecycleSuite(
                "fmv",
                "config/render-tests/fh2-fmv.fh2test",
                include_opening_movies=True,
                expect_ui4_elide=False,
            ),
        )
    return {s.name: s for s in suites}


def _resolve_state_logs_dir(out_dir: Path) -> Path:
    state_root = out_dir.with_name(out_dir.name + ".state")
    user_logs = state_root / "user" / "logs"
    if user_logs.exists():
        return user_logs
    return state_root / "logs"


def _match_ui4_elide(line: str) -> tuple[str, int, int] | None:
    for pattern in UI4_ELIDE_PATTERNS:
        m = pattern.search(line)
        if m:
            return m.group(1), int(m.group(2)), int(m.group(3))
    return None


def evaluate_run_dir(out_dir: Path, expect_ui4_elide: bool = True) -> dict[str, Any]:
    failures: list[str] = []
    stats: dict[str, Any] = {
        "out_dir": str(out_dir),
        "result_status": None,
        "perf_rows": 0,
        "perf_columns": {},
        "max_xenos_gpu_ms": 0.0,
        "pm4_draw_indx_2_hits": 0,
        "crash_hits": 0,
        "ui4_elide_max_elided": 0,
        "ui4_elide_max_submitted": 0,
        "ui4_elide_lines": 0,
    }

    res_path = out_dir / "result.json"
    if not res_path.exists():
        failures.append(f"missing_result_json: {res_path}")
    else:
        res_data = json.loads(res_path.read_text(encoding="utf-8"))
        stats["result_status"] = res_data.get("result")
        if res_data.get("result") != "pass":
            failures.append(f"render_test_result={res_data.get('result')!r}")

    state_logs = _resolve_state_logs_dir(out_dir)
    if not state_logs.exists():
        failures.append(f"missing_state_logs: {state_logs}")
        return {"ok": False, "failures": failures, "stats": stats}

    perf_files = sorted(state_logs.glob("*.perf.csv"))
    if not perf_files:
        failures.append(f"missing_perf_csv in {state_logs}")
    else:
        perf_path = perf_files[-1]
        with perf_path.open("r", newline="", encoding="utf-8", errors="replace") as f:
            reader = csv.DictReader(f)
            fieldnames = list(reader.fieldnames or [])
            col_stats: dict[str, dict[str, Any]] = {
                c: {"max": 0, "nonzero_rows": 0, "sum": 0, "first_nonzero_frame": None}
                for c in ZERO_PERF_COLUMNS
                if c in fieldnames
            }
            rows = 0
            for row in reader:
                rows += 1
                frame_id = row.get("frame", row.get("source_frame_count", str(rows)))
                for c, cs in col_stats.items():
                    raw = row.get(c, "")
                    val = int(float(raw)) if raw not in ("", None) else 0
                    if val != 0:
                        cs["nonzero_rows"] += 1
                        cs["sum"] += val
                        if val > cs["max"]:
                            cs["max"] = val
                        if cs["first_nonzero_frame"] is None:
                            cs["first_nonzero_frame"] = str(frame_id)
            stats["perf_rows"] = rows
            stats["perf_columns"] = col_stats
            if rows == 0:
                failures.append("perf_csv_empty")
            for c in ZERO_PERF_COLUMNS:
                if c not in col_stats:
                    continue
                cs = col_stats[c]
                if cs["nonzero_rows"] > 0:
                    failures.append(
                        f"{c} nonzero: rows={cs['nonzero_rows']} max={cs['max']} "
                        f"sum={cs['sum']} first_frame={cs['first_nonzero_frame']}"
                    )

    jsonl_files = sorted(state_logs.glob("*.jsonl"))
    if jsonl_files:
        max_xgpu = 0.0
        bad_xgpu_frame: str | None = None
        for line in jsonl_files[-1].read_text(encoding="utf-8", errors="replace").splitlines():
            if not line.strip():
                continue
            try:
                ev = json.loads(line)
            except json.JSONDecodeError:
                continue
            if ev.get("event") == "perf.hitch":
                try:
                    xg = float(ev.get("xenos_gpu_ms", 0.0))
                except (TypeError, ValueError):
                    xg = 0.0
                if xg > max_xgpu:
                    max_xgpu = xg
                    if bad_xgpu_frame is None and xg > 0.0:
                        bad_xgpu_frame = str(ev.get("frame_seq", "?"))
        stats["max_xenos_gpu_ms"] = max_xgpu
        if max_xgpu > 0.0:
            failures.append(f"xenos_gpu_ms nonzero: max={max_xgpu:.2f} first_frame={bad_xgpu_frame}")

    runtime_log = state_logs / "runtime.log"
    if not runtime_log.exists():
        failures.append(f"missing_runtime_log: {runtime_log}")
    else:
        max_elided = 0
        max_submitted = 0
        first_submitted_frame: str | None = None
        elide_lines = 0
        pm4_hits = 0
        crash_hits = 0
        for line in runtime_log.read_text(encoding="utf-8", errors="replace").splitlines():
            if "PM4_DRAW_INDX_2" in line:
                pm4_hits += 1
            if CRASH_RE.search(line):
                crash_hits += 1
            matched = _match_ui4_elide(line)
            if matched is not None:
                frm, el, sub = matched
                elide_lines += 1
                if el > max_elided:
                    max_elided = el
                if sub > max_submitted:
                    max_submitted = sub
                if sub > 0 and first_submitted_frame is None:
                    first_submitted_frame = frm
        stats["pm4_draw_indx_2_hits"] = pm4_hits
        stats["crash_hits"] = crash_hits
        stats["ui4_elide_lines"] = elide_lines
        stats["ui4_elide_max_elided"] = max_elided
        stats["ui4_elide_max_submitted"] = max_submitted
        if pm4_hits > 0:
            failures.append(f"PM4_DRAW_INDX_2 hits={pm4_hits}")
        if crash_hits > 0:
            failures.append(f"crash_or_fault hits={crash_hits}")
        if max_submitted > 0:
            failures.append(
                f"ui4_draws_submitted nonzero: max={max_submitted} first_frame={first_submitted_frame}"
            )
        if expect_ui4_elide and (elide_lines == 0 or max_elided == 0):
            failures.append(f"ui4_elide_inactive: lines={elide_lines} max_elided={max_elided}")

    return {"ok": len(failures) == 0, "failures": failures, "stats": stats}


def _write_synthetic_run(
    root: Path,
    name: str,
    perf_overrides: dict[str, int] | None = None,
    ui4_line: str = "[info] UI4 passive/elide stats frame=120: cmds=18 elide=1 elided=500 submitted=0\n",
    xenos_gpu_ms: str = "0.00",
    extra_log: str = "",
    use_user_subdir: bool = True,
) -> Path:
    out_dir = root / name
    logs_dir = root / f"{name}.state" / ("user/logs" if use_user_subdir else "logs")
    logs_dir.mkdir(parents=True, exist_ok=True)
    (out_dir / "result.json").parent.mkdir(parents=True, exist_ok=True)
    (out_dir / "result.json").write_text(json.dumps({"result": "pass"}), encoding="utf-8")

    headers = ["frame", *ZERO_PERF_COLUMNS]
    row_base = {c: 0 for c in ZERO_PERF_COLUMNS}
    with (logs_dir / "session.perf.csv").open("w", newline="", encoding="utf-8") as f:
        w = csv.DictWriter(f, fieldnames=headers)
        w.writeheader()
        for frm in (1, 2, 3):
            row = {"frame": frm, **row_base}
            if frm == 2 and perf_overrides:
                row.update(perf_overrides)
            w.writerow(row)

    ev = {"event": "perf.hitch", "frame_seq": "2", "xenos_gpu_ms": xenos_gpu_ms}
    (logs_dir / "session.jsonl").write_text(json.dumps(ev) + "\n", encoding="utf-8")
    (logs_dir / "runtime.log").write_text(ui4_line + extra_log, encoding="utf-8")
    return out_dir


def run_self_tests() -> int:
    with tempfile.TemporaryDirectory(prefix="zero_xenos_selftest_") as td:
        root = Path(td)
        base = _write_synthetic_run(root, "baseline")
        r_base = evaluate_run_dir(base)
        if not r_base["ok"]:
            print(f"FAIL: baseline synthetic run should pass, got: {r_base['failures']}")
            return 1
        print("PASS: baseline synthetic Zero-Xenos fixture")

        cases = [
            ("NC-ZX1", {"perf_overrides": {"draw_calls": 1}}, "draw_calls"),
            ("NC-ZX2", {"perf_overrides": {"resolve_readback_requests": 1}}, "resolve_readback_requests"),
            ("NC-ZX3", {"perf_overrides": {"gpu_memory_allocations": 1}}, "gpu_memory_allocations"),
            (
                "NC-ZX4",
                {
                    "ui4_line": (
                        "[info] UI4 passive/elide stats frame=120: cmds=18 elide=1 "
                        "elided=50 submitted=1\n"
                    )
                },
                "ui4_draws_submitted",
            ),
            (
                "NC-ZX5",
                {"perf_overrides": {"gpu_renderings": 1, "fh1_surface_count": 1}},
                ("gpu_renderings", "fh1_surface_count"),
            ),
        ]
        for nc_id, kwargs, expected_tokens in cases:
            d = _write_synthetic_run(root, nc_id, **kwargs)
            res = evaluate_run_dir(d)
            joined = " | ".join(res["failures"])
            tokens = (expected_tokens,) if isinstance(expected_tokens, str) else expected_tokens
            if res["ok"] or not all(t in joined for t in tokens):
                print(f"FAIL: {nc_id} did not fail with {tokens}; ok={res['ok']} failures={res['failures']}")
                return 1
            print(f"PASS: {nc_id} caught -> {joined}")
    print("verify-zero-xenos-lifecycle --self-test: ALL PASS")
    return 0


def build_suite_command(
    repo_root: Path,
    spec: LifecycleSuite,
    state_root: Path,
    suite_out: Path,
    build_directory: Path | None = None,
) -> list[str]:
    runner = repo_root / "tools" / "run-fh2-render-test.py"
    cmd = [
        sys.executable,
        str(runner),
        str(repo_root / spec.scenario_rel),
        "--state-root",
        str(state_root),
        "--output",
        str(suite_out),
    ]
    if build_directory is not None:
        cmd.extend(["--build-directory", str(build_directory)])
    if spec.include_opening_movies:
        cmd.append("--include-opening-movies")
    args_to_pass = spec.extra_args if spec.extra_args else DEFAULT_NATIVE_ARGS
    for arg in args_to_pass:
        cmd.append(f"--game-argument={arg}")
    return cmd


def run_lifecycle(
    repo_root: Path,
    state_root: Path,
    out_dir: Path,
    suite_names: list[str],
    build_directory: Path | None = None,
) -> int:
    all_suites = build_lifecycle_suites(repo_root)
    unknown = [n for n in suite_names if n not in all_suites]
    if unknown:
        print(f"ERROR: unknown suites {unknown}; available: {list(all_suites.keys())}", file=sys.stderr)
        return 2

    out_dir.mkdir(parents=True, exist_ok=True)
    report: dict[str, Any] = {
        "schema": "lavender-shift.zero-xenos-lifecycle-report.v1",
        "utc": datetime.now(timezone.utc).isoformat(),
        "state_root": str(state_root),
        "suites": {},
        "all_passed": True,
    }

    for name in suite_names:
        spec = all_suites[name]
        suite_out = out_dir / name
        suite_state = out_dir / f"{name}.state"
        if suite_out.exists():
            shutil.rmtree(suite_out)
        if suite_state.exists():
            shutil.rmtree(suite_state)

        cmd = build_suite_command(repo_root, spec, state_root, suite_out, build_directory)
        print(f"\n[zero-xenos] === Running suite '{name}' ({spec.scenario_rel}) ===", flush=True)
        proc = subprocess.run(cmd, cwd=str(repo_root), timeout=spec.timeout_sec)
        ev = evaluate_run_dir(suite_out, expect_ui4_elide=spec.expect_ui4_elide)
        if spec.expect_xenos_nonzero:
            dc = ev["stats"].get("perf_columns", {}).get("draw_calls", {})
            passed_nc = proc.returncode == 0 and (not ev["ok"]) and dc.get("max", 0) > 0
            ev["negative_control_passed"] = passed_nc
            ev["expected_mode"] = "xenos_nonzero_must_fail_gate"
            if not passed_nc:
                report["all_passed"] = False
            print(
                f"[zero-xenos] NC '{name}': rc={proc.returncode} draw_calls_max={dc.get('max', 0)} "
                f"gate_ok={ev['ok']} -> {'PASS (caught Xenos)' if passed_nc else 'FAIL'}",
                flush=True,
            )
        else:
            suite_ok = proc.returncode == 0 and ev["ok"]
            if not suite_ok:
                report["all_passed"] = False
            print(
                f"[zero-xenos] Suite '{name}': rc={proc.returncode} rows={ev['stats']['perf_rows']} "
                f"elided={ev['stats']['ui4_elide_max_elided']} submitted={ev['stats']['ui4_elide_max_submitted']} "
                f"-> {'PASS' if suite_ok else 'FAIL'} {ev['failures']}",
                flush=True,
            )
        ev["returncode"] = proc.returncode
        report["suites"][name] = ev

    rep_path = out_dir / "zero_xenos_lifecycle_report.json"
    rep_path.write_text(json.dumps(report, indent=2), encoding="utf-8")
    print(f"\n[zero-xenos] Wrote report: {rep_path} | all_passed={report['all_passed']}")
    return 0 if report["all_passed"] else 1


def main() -> int:
    ap = argparse.ArgumentParser(description="Verify Zero-Xenos full-lifecycle hard gates.")
    ap.add_argument("--self-test", action="store_true", help="Run NC-ZX1..NC-ZX5 synthetic negative controls")
    ap.add_argument("--negative-control", action="store_true", help="Alias for --self-test")
    ap.add_argument("--check-dir", type=Path, help="Evaluate an existing run-fh2-render-test.py output dir")
    ap.add_argument("--no-require-ui4-elide", action="store_true", help="Do not require UI4 elide lines for --check-dir")
    ap.add_argument("--run-lifecycle", action="store_true", help="Execute lifecycle suites and verify Zero-Xenos")
    ap.add_argument("--state-root", type=Path, help="Read-only pinned render seed for --run-lifecycle")
    ap.add_argument("--out-dir", type=Path, help="Output directory for --run-lifecycle")
    ap.add_argument("--build-directory", type=Path, help="Build directory containing lavender_shift.exe")
    ap.add_argument("--suites", type=str, default="all", help="Comma-separated suite names or 'all'")
    args = ap.parse_args()

    repo_root = Path(__file__).resolve().parent.parent
    if args.self_test or args.negative_control:
        return run_self_tests()
    if args.check_dir:
        res = evaluate_run_dir(args.check_dir, expect_ui4_elide=not args.no_require_ui4_elide)
        print(json.dumps(res, indent=2))
        return 0 if res["ok"] else 1
    if args.run_lifecycle:
        if not args.state_root or not args.out_dir:
            ap.error("--run-lifecycle requires --state-root and --out-dir")
        all_names = list(build_lifecycle_suites(repo_root).keys())
        names = all_names if args.suites.strip().lower() == "all" else [
            s.strip() for s in args.suites.split(",") if s.strip()
        ]
        return run_lifecycle(repo_root, args.state_root, args.out_dir, names, args.build_directory)
    ap.error("Specify one of --self-test, --check-dir, or --run-lifecycle")
    return 2


if __name__ == "__main__":
    raise SystemExit(main())
