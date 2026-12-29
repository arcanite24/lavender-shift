#!/usr/bin/env python3
"""Unit tests for tools/verify-zero-xenos-lifecycle.py (including NC-ZX1..NC-ZX5)."""
from __future__ import annotations

import importlib.util
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

TOOLS_DIR = Path(__file__).resolve().parents[1]
REPO_ROOT = TOOLS_DIR.parent


def _load_module():
    path = TOOLS_DIR / "verify-zero-xenos-lifecycle.py"
    spec = importlib.util.spec_from_file_location("verify_zero_xenos_lifecycle", path)
    assert spec and spec.loader
    mod = importlib.util.module_from_spec(spec)
    sys.modules["verify_zero_xenos_lifecycle"] = mod
    spec.loader.exec_module(mod)
    return mod


MODULE = _load_module()


class TestZeroXenosLifecycleVerifier(unittest.TestCase):
    def test_lifecycle_suites_reference_existing_fh2_scenarios_and_lavender_cvars(self) -> None:
        suites = MODULE.build_lifecycle_suites(REPO_ROOT)
        self.assertIn("freeroam", suites)
        self.assertIn("hud", suites)
        self.assertIn("showroom", suites)
        self.assertIn("xenos_bisect_nc", suites)
        self.assertTrue(suites["xenos_bisect_nc"].expect_xenos_nonzero)
        for name, spec in suites.items():
            with self.subTest(suite=name):
                self.assertTrue((REPO_ROOT / spec.scenario_rel).is_file(), spec.scenario_rel)
        cmd = MODULE.build_suite_command(
            REPO_ROOT, suites["freeroam"], Path("seed"), Path("out/freeroam")
        )
        self.assertEqual(Path(cmd[1]).name, "run-fh2-render-test.py")
        self.assertIn("--game-argument=--lavender_native_renderer=native", cmd)
        self.assertIn("--game-argument=--lavender_native_renderer_bypass_stage=4", cmd)
        self.assertIn("--game-argument=--lavender_ui4_native_elide=true", cmd)

        nc_cmd = MODULE.build_suite_command(
            REPO_ROOT, suites["xenos_bisect_nc"], Path("seed"), Path("out/nc")
        )
        self.assertIn("--game-argument=--lavender_native_renderer=xenos", nc_cmd)

    def test_accepts_both_lavender_and_legacy_log_layouts_and_ui4_elide_lines(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            # 1. Lavender layout: <out>.state/user/logs + graphics_hooks.cpp log line
            d1 = MODULE._write_synthetic_run(
                root,
                "lavender_layout",
                ui4_line="[info] UI4 passive/elide stats frame=240: cmds=42 elide=1 elided=420 submitted=0\n",
                use_user_subdir=True,
            )
            r1 = MODULE.evaluate_run_dir(d1)
            self.assertTrue(r1["ok"], r1["failures"])
            self.assertEqual(r1["stats"]["ui4_elide_max_elided"], 420)

            # 2. Flat layout: <out>.state/logs + Ui4Elide line
            d2 = MODULE._write_synthetic_run(
                root,
                "flat_layout",
                ui4_line="[info] Ui4Elide (frame=120): elided=300 submitted=0\n",
                use_user_subdir=False,
            )
            r2 = MODULE.evaluate_run_dir(d2)
            self.assertTrue(r2["ok"], r2["failures"])
            self.assertEqual(r2["stats"]["ui4_elide_max_elided"], 300)

    def test_negative_controls_nc_zx1_through_nc_zx5_and_runtime_faults(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            cases = [
                ("NC-ZX1", {"perf_overrides": {"draw_calls": 1}}, "draw_calls"),
                ("NC-ZX2", {"perf_overrides": {"resolve_readback_requests": 1}}, "resolve_readback_requests"),
                ("NC-ZX3", {"perf_overrides": {"gpu_memory_allocations": 1}}, "gpu_memory_allocations"),
                (
                    "NC-ZX4",
                    {"ui4_line": "[info] UI4 passive/elide stats frame=120: cmds=10 elide=1 elided=50 submitted=2\n"},
                    "ui4_draws_submitted",
                ),
                (
                    "NC-ZX5",
                    {"perf_overrides": {"gpu_renderings": 1, "fh1_surface_count": 1}},
                    "fh1_surface_count",
                ),
                ("NC-XGPU", {"xenos_gpu_ms": "1.25"}, "xenos_gpu_ms"),
                ("NC-PM4", {"extra_log": "[warn] PM4_DRAW_INDX_2 encountered\n"}, "PM4_DRAW_INDX_2"),
                ("NC-CRASH", {"extra_log": "[error] Unhandled exception 0xC0000005\n"}, "crash_or_fault"),
                ("NC-NO-ELIDE", {"ui4_line": "[info] boot ok\n"}, "ui4_elide_inactive"),
            ]
            for nc_id, kwargs, token in cases:
                with self.subTest(nc=nc_id):
                    d = MODULE._write_synthetic_run(root, nc_id, **kwargs)
                    res = MODULE.evaluate_run_dir(d)
                    self.assertFalse(res["ok"], f"{nc_id} should have failed")
                    self.assertIn(token, " | ".join(res["failures"]))

    def test_cli_self_test_passes(self) -> None:
        proc = subprocess.run(
            [sys.executable, str(TOOLS_DIR / "verify-zero-xenos-lifecycle.py"), "--self-test"],
            capture_output=True,
            text=True,
            check=False,
        )
        self.assertEqual(proc.returncode, 0, proc.stdout + "\n" + proc.stderr)
        self.assertIn("ALL PASS", proc.stdout)


if __name__ == "__main__":
    unittest.main()
