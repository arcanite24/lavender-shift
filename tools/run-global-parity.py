#!/usr/bin/env python3
"""Zero-False-Pass Global Visual & Structural Parity Runner for Lavender Shift (FH2 TU2).

Runs all deterministic lockstep suites against a pinned read-only render seed, captures
synchronized Paired Parity Bundles (`xenos.fh1frame` + `guest_state.json` +
`native_manifest.json` + `native_depth.f32` + `temporal_trace.jsonl`), executes BOTH
`compare-native-renderer.py` (Level 1-4 hard floors + object-masked regions + hitch/temporal)
AND mandatory `tools/re/runtime-parity-analyzer.py` (5-layer structural Xenos oracle),
and ALWAYS writes `global_parity_report.json` + `defect_backlog.{json,md}`.

Exits 0 ONLY when EVERY suite passes integrity, Level 1-4 visual/HUD/temporal/hitch floors,
and the 5-layer structural Xenos analyzer. Exits 2 on ANY RED gate (zero silent passes).
"""

from __future__ import annotations

import argparse
import datetime as dt
import json
import statistics
import subprocess
import sys
from pathlib import Path
from typing import Any

DEFAULT_SUITES: list[dict[str, Any]] = [
    {
        "id": "suite_01_freeroam_cameras",
        "scenario": "config/render-tests/parity/suite_01_freeroam_cameras.fh2test",
        "mode": "3d",
        "weight": 0.25,
    },
    {
        "id": "suite_02_festival_hub_tod",
        "scenario": "config/render-tests/parity/suite_02_festival_hub_tod.fh2test",
        "mode": "3d",
        "weight": 0.20,
    },
    {
        "id": "suite_03_biomes_tod",
        "scenario": "config/render-tests/parity/suite_03_biomes_tod.fh2test",
        "mode": "3d",
        "weight": 0.20,
    },
    {
        "id": "suite_04_race_parity",
        "scenario": "config/render-tests/parity/suite_04_race_parity.fh2test",
        "mode": "3d",
        "weight": 0.15,
    },
    {
        "id": "suite_05_stage4_hud",
        "scenario": "config/render-tests/parity/suite_05_stage4_hud.fh2test",
        "mode": "hud",
        "weight": 0.10,
    },
    {
        "id": "suite_06_showroom_hub",
        "scenario": "config/render-tests/parity/suite_06_showroom_hub.fh2test",
        "mode": "3d",
        "weight": 0.10,
    },
]


def run_structural_analyzer(
    repo_root: Path,
    bundle_dir: Path,
    compare_dir: Path,
    trace_path: Path,
    out_dir: Path,
) -> dict[str, Any]:
    """Run mandatory shift-engine 5-layer runtime-parity-analyzer.py on a suite's bundles."""
    analyzer = repo_root / "tools" / "re" / "runtime-parity-analyzer.py"
    if not analyzer.is_file():
        return {
            "passed": False,
            "returncode": 2,
            "error": f"missing analyzer wrapper: {analyzer}",
            "ledger_path": None,
        }
    cmd = [
        sys.executable,
        str(analyzer),
        "--game",
        "fh2",
        "--bundle-dir",
        str(bundle_dir),
        "--compare-dir",
        str(compare_dir),
        "--out-dir",
        str(out_dir),
        "--max-flip-mean",
        "0.12",
    ]
    if trace_path.is_file():
        cmd += ["--trace", str(trace_path)]
    print(f"\n[global-parity] Structural analyzer: {' '.join(cmd)}")
    res = subprocess.run(cmd, cwd=str(repo_root), capture_output=True, text=True)
    if res.stdout:
        print(res.stdout.rstrip())
    if res.stderr:
        print(res.stderr.rstrip(), file=sys.stderr)
    ledger_path = out_dir / "parity_ledger.json"
    ledger = json.loads(ledger_path.read_text(encoding="utf-8")) if ledger_path.is_file() else None
    passed = (res.returncode == 0) and bool(ledger and ledger.get("overall_passed", False))
    return {
        "passed": passed,
        "returncode": int(res.returncode),
        "error_count": int(ledger.get("error_count", -1)) if ledger else -1,
        "warning_count": int(ledger.get("warning_count", 0)) if ledger else 0,
        "bundle_count": len(ledger.get("bundles", [])) if ledger else 0,
        "ledger_path": str(ledger_path) if ledger_path.is_file() else None,
        "defects": (ledger.get("defects", []) if ledger else []),
    }


def run_suite(
    repo_root: Path,
    suite: dict[str, Any],
    state_root: Path,
    build_dir: Path,
    out_dir: Path,
    extra_args: list[str],
    native_args: list[str],
    timeout: int,
    reuse_existing: bool,
) -> tuple[dict[str, Any], dict[str, Any] | None]:
    suite_out = out_dir / suite["id"]
    report_path = suite_out / "parity_report.json"
    bundle_dir = suite_out / "bundles"
    trace_path = suite_out / "temporal_trace.jsonl"
    lockstep_dir = suite_out / ("hud_lockstep_run" if suite["mode"] == "hud" else "lockstep_run")
    structural_dir = suite_out / "structural_ledger"

    if not (reuse_existing and report_path.exists()):
        cmd = [
            sys.executable,
            str(repo_root / "tools" / "compare-native-renderer.py"),
            "--hud-lockstep" if suite["mode"] == "hud" else "--lockstep",
            "--scenario",
            str(repo_root / suite["scenario"]),
            "--state-root",
            str(state_root),
            "--build-directory",
            str(build_dir),
            "--out-dir",
            str(suite_out),
            "--timeout",
            str(timeout),
        ]
        if suite["mode"] == "3d":
            cmd += [
                "--bundle-dir",
                str(bundle_dir),
                "--require-bundles",
                "--extra-arg=--gpu_record_thread=false",
                "--extra-arg=--draw_resolution_scale_x=1",
                "--extra-arg=--draw_resolution_scale_y=1",
                f"--native-arg=--lavender_parity_bundle_dir={bundle_dir}",
                f"--native-arg=--lavender_parity_trace_path={trace_path}",
                "--native-arg=--lavender_parity_strict_retail=true",
            ]
        elif suite["mode"] == "hud":
            cmd += [
                "--extra-arg=--draw_resolution_scale_x=1",
                "--extra-arg=--draw_resolution_scale_y=1",
                "--extra-arg=--anisotropic_override=-1",
                "--native-arg=--lavender_native_renderer_bypass_stage=4",
                "--native-arg=--lavender_ui4_passive_capture=true",
                "--native-arg=--lavender_ui4_native_elide=false",
            ]
        for a in extra_args:
            cmd.append(f"--extra-arg={a}")
        for a in native_args:
            cmd.append(f"--native-arg={a}")
        print(f"\n[global-parity] Running {suite['id']} ({suite['mode']})...")
        res = subprocess.run(cmd, cwd=str(repo_root))
        # Return code 2 means parity_report.json was written with RED gate failures; keep going to collect full backlog!
        if not report_path.exists():
            raise SystemExit(f"Suite {suite['id']} crashed before writing parity_report.json (exit {res.returncode})")

    report = json.loads(report_path.read_text(encoding="utf-8"))
    structural: dict[str, Any] | None = None
    if suite["mode"] == "3d":
        structural = run_structural_analyzer(
            repo_root, bundle_dir, lockstep_dir, trace_path, structural_dir
        )
    return report, structural


def build_defect_backlog(suite_reports: dict[str, dict[str, Any]]) -> list[dict[str, Any]]:
    items: list[dict[str, Any]] = []
    for sid, rep in suite_reports.items():
        # Include every Level 1-4 gate failure first (highest priority)
        for fg in (rep.get("gates") or {}).get("failed_gates", []):
            items.append(
                {
                    "suite": sid,
                    "frame": fg.get("frame", sid),
                    "mode": rep.get("mode", "lockstep"),
                    "severity": 100.0 + (5 - int(fg.get("level", 4))) * 10.0,
                    "defect_class": f"L{fg.get('level')}_{fg.get('gate')}",
                    "de00_mean": 0.0,
                    "ssim_mean": 0.0,
                    "x": 0,
                    "y": 0,
                    "frame_loss": float((rep.get("aggregate") or {}).get("parity_loss", 0.0)),
                    "message": fg.get("message", ""),
                }
            )
        if rep.get("mode") == "hud_lockstep":
            for f in rep.get("frames", []):
                for qname, q in (f.get("quadrants") or {}).items():
                    if q.get("active_px_xenos", 0) > 0 and q.get("iou", 1.0) < 0.85:
                        sev = (1.0 - q["iou"]) * 40.0 + q.get("de00_masked", 0.0) * 0.5
                        items.append(
                            {
                                "suite": sid,
                                "frame": f["frame"],
                                "mode": "hud",
                                "severity": round(sev, 3),
                                "defect_class": f"HUD_QUAD_{qname.upper()}",
                                "de00_mean": q.get("de00_masked", 0.0),
                                "ssim_mean": q.get("ssim_masked", 0.0),
                                "hud_iou": q.get("iou", 0.0),
                                "x": 0,
                                "y": 0,
                                "frame_loss": f["parity_loss"],
                            }
                        )
            continue

        for f in rep.get("frames", []):
            for hs in f.get("hotspots", []):
                items.append(
                    {
                        "suite": sid,
                        "frame": f["frame"],
                        "mode": "3d",
                        "severity": hs["severity"],
                        "defect_class": hs["defect_class"],
                        "de00_mean": hs["de00_mean"],
                        "ssim_mean": hs["ssim_mean"],
                        "x": hs["x"],
                        "y": hs["y"],
                        "frame_loss": f["parity_loss"],
                    }
                )
    items.sort(key=lambda d: d["severity"], reverse=True)
    return items


def write_backlog_markdown(
    out_path: Path,
    summary: dict[str, Any],
    backlog: list[dict[str, Any]],
) -> None:
    lines: list[str] = [
        "# Global Native ForzaTech vs Xenos Parity Backlog (FH2 TU2 — Zero-False-Pass v2)",
        "",
        f"- **Generated:** `{summary['generated_utc']}`",
        f"- **Overall Verdict:** `{'PASS' if summary['overall_passed'] else 'FAIL (RED GATES OPEN)'}`",
        f"- **Global Parity Loss (v2):** `{summary['global_parity_loss']:.5f}` "
        f"(3D=`{summary['loss_3d']:.5f}`, HUD=`{summary.get('loss_hud')}`, "
        f"Temporal=`{summary.get('loss_temporal')}`)",
        f"- **Integrity:** `{'PASS' if summary['integrity_ok'] else 'FAIL'}` | "
        f"**Level 1-4 Visual/Runtime Gates:** `{'PASS' if summary['visual_gates_ok'] else 'FAIL'}` | "
        f"**5-Layer Structural Analyzer:** `{'PASS' if summary['structural_ok'] else 'FAIL'}`",
        "",
        "## Per-Suite Summary",
        "",
        "| Suite | Mode | Verdict | Loss (v2) | MS-SSIM / IoU | dE00 | FLIP | SteadyMax ms | Structural | Integrity |",
        "| :--- | :--- | :--- | ---: | ---: | ---: | ---: | ---: | :--- | :--- |",
    ]
    for s in summary["suites"]:
        agg = s["aggregate"]
        st = s.get("structural")
        st_str = "N/A (HUD)" if s["mode"] == "hud" else ("PASS" if (st and st.get("passed")) else f"FAIL (err={st.get('error_count', -1) if st else -1})")
        if s["mode"] == "hud":
            m1 = f"IoU={agg['hud_iou']:.4f}"
            de = f"{agg['de00_masked']:.2f}"
            fl = "-"
        else:
            m1 = f"{agg['ms_ssim']:.4f}"
            de = f"{agg['de00_mean']:.2f}"
            fl = f"{agg.get('flip_mean', 0.0):.4f}"
        steady_ms = (s.get("gates") or {}).get("steady_max_ms", 0.0)
        lines.append(
            f"| `{s['id']}` | {s['mode']} | {'PASS' if s['suite_passed'] else 'FAIL'} | "
            f"{agg['parity_loss']:.5f} | {m1} | {de} | {fl} | {steady_ms:.1f} | {st_str} | "
            f"{'PASS' if s['integrity_ok'] else 'FAIL'} |"
        )

    lines += [
        "",
        "## Top Ranked Defects & Failed Gates",
        "",
        "| Rank | Suite | Frame | Defect Class | Severity | Detail |",
        "| ---: | :--- | :--- | :--- | ---: | :--- |",
    ]
    for i, item in enumerate(backlog[:40], 1):
        detail = item.get("message") or f"dE00={item['de00_mean']:.1f}, SSIM={item['ssim_mean']:.3f} @ ({item['x']},{item['y']})"
        lines.append(
            f"| {i} | `{item['suite']}` | `{item['frame']}` | `{item['defect_class']}` | "
            f"{item['severity']:.2f} | {detail} |"
        )
    out_path.write_text("\n".join(lines) + "\n", encoding="utf-8")


def main() -> int:
    ap = argparse.ArgumentParser(description="Run all FH2 TU2 Zero-False-Pass v2 parity suites.")
    ap.add_argument("--state-root", type=Path, required=True, help="Pinned read-only FH2 render seed")
    ap.add_argument("--out-dir", type=Path, required=True, help="Output directory for all suite reports")
    ap.add_argument("--build-directory", type=Path, default=Path("out/build/win-amd64-release"))
    ap.add_argument("--suites", nargs="*", help="Optional subset of suite IDs to run")
    ap.add_argument("--quality-preset", type=int, default=4, help="Native ForzaTech quality preset (4=Retail Pure)")
    ap.add_argument("--baseline", type=Path, help="Optional previous global_parity_report.json to diff against")
    ap.add_argument("--extra-arg", action="append", default=[])
    ap.add_argument("--native-arg", action="append", default=[])
    ap.add_argument("--timeout", type=int, default=240)
    ap.add_argument("--reuse-existing", action="store_true", help="Reuse existing suite parity_report.json if present")
    args = ap.parse_args()

    repo_root = Path(__file__).resolve().parent.parent
    args.out_dir = args.out_dir.resolve()
    args.out_dir.mkdir(parents=True, exist_ok=True)

    selected = DEFAULT_SUITES
    if args.suites:
        want = set(args.suites)
        selected = [s for s in DEFAULT_SUITES if s["id"] in want]
        if not selected:
            raise SystemExit(f"No matching suites in {args.suites}")

    suite_reports: dict[str, dict[str, Any]] = {}
    suite_summaries: list[dict[str, Any]] = []
    all_integrity_ok = True
    all_visual_gates_ok = True
    all_structural_ok = True
    losses_3d: list[tuple[float, float]] = []
    hud_losses: list[float] = []
    temporal_losses: list[float] = []

    native_args = list(args.native_arg)
    if not any(a.startswith("--lavender_native_renderer_quality=") for a in native_args):
        native_args.append(f"--lavender_native_renderer_quality={args.quality_preset}")

    for suite in selected:
        rep, structural = run_suite(
            repo_root,
            suite,
            args.state_root,
            args.build_directory,
            args.out_dir,
            args.extra_arg,
            native_args,
            args.timeout,
            args.reuse_existing,
        )
        suite_reports[suite["id"]] = rep
        agg = rep["aggregate"]
        ig_ok = bool(rep["integrity"]["integrity_ok"])
        gates_ok = bool((rep.get("gates") or {}).get("passed", False))
        st_ok = True if suite["mode"] == "hud" else bool(structural and structural.get("passed", False))
        suite_passed = ig_ok and gates_ok and st_ok
        if not ig_ok:
            all_integrity_ok = False
        if not gates_ok:
            all_visual_gates_ok = False
        if not st_ok:
            all_structural_ok = False

        if suite["mode"] == "hud":
            hud_losses.append(float(agg["parity_loss"]))
        else:
            losses_3d.append((float(suite["weight"]), float(agg["parity_loss"])))
        t_loss = (rep.get("temporal") or {}).get("temporal_loss")
        if t_loss is not None:
            temporal_losses.append(float(t_loss))

        suite_summaries.append(
            {
                "id": suite["id"],
                "mode": suite["mode"],
                "weight": suite["weight"],
                "suite_passed": suite_passed,
                "integrity_ok": ig_ok,
                "integrity_failures": rep["integrity"]["failures"],
                "gates": rep.get("gates"),
                "structural": structural,
                "aggregate": agg,
                "temporal": rep.get("temporal"),
            }
        )

    w_sum = sum(w for w, _ in losses_3d) or 1.0
    loss_3d = sum(w * v for w, v in losses_3d) / w_sum if losses_3d else 0.0
    loss_hud = statistics.mean(hud_losses) if hud_losses else None
    loss_temporal = statistics.mean(temporal_losses) if temporal_losses else None

    parts: list[tuple[float, float]] = [(0.80, loss_3d)]
    if loss_hud is not None:
        parts.append((0.12, loss_hud))
    if loss_temporal is not None:
        parts.append((0.08, loss_temporal))
    pw = sum(w for w, _ in parts)
    global_loss = sum(w * v for w, v in parts) / pw

    overall_passed = bool(all_integrity_ok and all_visual_gates_ok and all_structural_ok)
    summary: dict[str, Any] = {
        "schema": "lavender-shift.global-parity-report.v2",
        "generated_utc": dt.datetime.now(dt.timezone.utc).isoformat(timespec="seconds"),
        "overall_passed": overall_passed,
        "global_parity_loss": round(global_loss, 5),
        "loss_3d": round(loss_3d, 5),
        "loss_hud": round(loss_hud, 5) if loss_hud is not None else None,
        "loss_temporal": round(loss_temporal, 5) if loss_temporal is not None else None,
        "integrity_ok": all_integrity_ok,
        "visual_gates_ok": all_visual_gates_ok,
        "structural_ok": all_structural_ok,
        "suites": suite_summaries,
    }

    if args.baseline and args.baseline.exists():
        prev = json.loads(args.baseline.read_text(encoding="utf-8"))
        prev_g = float(prev["global_parity_loss"])
        delta = global_loss - prev_g
        summary["delta_vs_baseline"] = {
            "baseline_global_loss": prev_g,
            "current_global_loss": round(global_loss, 5),
            "delta": round(delta, 5),
            "improved": delta < 0.0,
        }

    backlog = build_defect_backlog(suite_reports)
    (args.out_dir / "global_parity_report.json").write_text(json.dumps(summary, indent=2), encoding="utf-8")
    (args.out_dir / "defect_backlog.json").write_text(json.dumps(backlog, indent=2), encoding="utf-8")
    write_backlog_markdown(args.out_dir / "defect_backlog.md", summary, backlog)

    print("\n================ GLOBAL PARITY SUMMARY (FH2 TU2 v2) ================")
    for s in suite_summaries:
        agg = s["aggregate"]
        st = s.get("structural")
        st_lbl = "HUD" if s["mode"] == "hud" else ("STRUCT:PASS" if (st and st.get("passed")) else "STRUCT:FAIL")
        verdict = "PASS" if s["suite_passed"] else "FAIL"
        if s["mode"] == "hud":
            print(f"  {s['id']:28s} [{verdict}] loss={agg['parity_loss']:.5f}  hud_iou={agg['hud_iou']:.4f}  de00={agg['de00_masked']:.2f}")
        else:
            print(
                f"  {s['id']:28s} [{verdict}] loss={agg['parity_loss']:.5f}  ms_ssim={agg['ms_ssim']:.4f}  "
                f"de00={agg['de00_mean']:.2f}  flip={agg.get('flip_mean', 0.0):.4f}  {st_lbl}"
            )
    print("--------------------------------------------------------------------")
    print(
        f"  GLOBAL PARITY LOSS = {summary['global_parity_loss']:.5f}  "
        f"(VERDICT={'PASS' if overall_passed else 'FAIL'}, "
        f"integrity={'PASS' if all_integrity_ok else 'FAIL'}, "
        f"gates={'PASS' if all_visual_gates_ok else 'FAIL'}, "
        f"structural={'PASS' if all_structural_ok else 'FAIL'})"
    )
    print(f"  Wrote: {args.out_dir / 'global_parity_report.json'}")
    print(f"  Wrote: {args.out_dir / 'defect_backlog.md'}")
    return 0 if overall_passed else 2


if __name__ == "__main__":
    raise SystemExit(main())
