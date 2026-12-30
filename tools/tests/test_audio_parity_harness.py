#!/usr/bin/env python3
"""Offline unit tests for FH2 Paired Audio Parity Harness (tools/run-fh2-audio-parity.py)."""
from __future__ import annotations

import importlib.util
import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

TOOLS_DIR = Path(__file__).resolve().parents[1]
REPO_ROOT = TOOLS_DIR.parent


def _load_audio_harness():
    path = TOOLS_DIR / "run-fh2-audio-parity.py"
    spec = importlib.util.spec_from_file_location("run_fh2_audio_parity", path)
    assert spec and spec.loader
    mod = importlib.util.module_from_spec(spec)
    sys.modules["run_fh2_audio_parity"] = mod
    spec.loader.exec_module(mod)
    return mod


ah = _load_audio_harness()


class TestFh2AudioParityHarness(unittest.TestCase):
    def test_scenario_script_is_valid_fh2test(self) -> None:
        sc = REPO_ROOT / ah.DEFAULT_AUDIO_SCENARIO
        self.assertTrue(sc.is_file(), f"Missing audio scenario: {sc}")
        lines = [ln.strip() for ln in sc.read_text(encoding="utf-8").splitlines() if ln.strip() and not ln.strip().startswith("#")]
        self.assertEqual(lines[0], "lavender-shift-fh2-render-test-v1")
        self.assertTrue(any(ln.startswith("audiocapture ") for ln in lines))
        self.assertTrue(any(ln.startswith("capture ") for ln in lines))
        self.assertTrue(any(ln.startswith("stop ") for ln in lines))

    def test_build_capture_commands_pair_oracle_and_native(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            cmd_o = ah.build_capture_command(
                REPO_ROOT, REPO_ROOT / ah.DEFAULT_AUDIO_SCENARIO, tmp / "seed",
                tmp / "build", tmp / "o_run", tmp / "o.wav", tmp / "o.jsonl",
                native_audio=False, timeout=180, extra_args=[],
            )
            cmd_n = ah.build_capture_command(
                REPO_ROOT, REPO_ROOT / ah.DEFAULT_AUDIO_SCENARIO, tmp / "seed",
                tmp / "build", tmp / "n_run", tmp / "n.wav", tmp / "n.jsonl",
                native_audio=True, timeout=180, extra_args=[],
            )
            self.assertIn("--game-argument=--lavender_native_audio=false", cmd_o)
            self.assertIn("--game-argument=--lavender_fmod_stereo=false", cmd_o)
            self.assertIn("--game-argument=--lavender_fmod_stereo_auto=false", cmd_o)
            self.assertIn("--game-argument=--lavender_native_audio=true", cmd_n)
            self.assertNotIn("--game-argument=--lavender_fmod_stereo=false", cmd_n)
            self.assertTrue(any(a.startswith("--game-argument=--lavender_audio_dump_wav=") for a in cmd_o))
            self.assertTrue(any(a.startswith("--game-argument=--lavender_audio_stem_log=") for a in cmd_n))

    def test_armed_only_telemetry_paused_masking_and_variable_fps_skip_time(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            jsonl = tmp / "stems.jsonl"
            out = tmp / "tel.json"
            rows = []
            # 10 unarmed warmup rows (should be excluded from rpm_series & track_series)
            for i in range(10):
                rows.append({
                    "frame": i + 1, "valid_driving": True, "audio_capture_armed": False,
                    "armed_elapsed_s": -1.0, "rpm": 7777.0, "radio_station": 0, "bus_gains": [1.0] * 22,
                })
            # 20 armed rows at variable FPS: 100 Hz for first 10 rows (0..0.1s), 10 Hz for next 10 (0.1..1.1s)
            # Station flips at armed row 15 (t=0.6s); Pause mutes FocusCar (bus_gains[0]=0) on last 3 rows.
            for j in range(20):
                t = (j * 0.01) if j < 10 else (0.10 + (j - 10) * 0.10)
                paused = j >= 17
                rows.append({
                    "frame": 11 + j, "valid_driving": True, "audio_capture_armed": True,
                    "armed_elapsed_s": round(t, 4), "rpm": 1905.0 if paused else (1000.0 + t * 4000.0),
                    "radio_station": 0 if j < 15 else 1,
                    "bus_gains": ([0.0] + [1.0] * 21) if paused else ([1.0] * 22),
                })
            jsonl.write_text("\n".join(json.dumps(r) for r in rows) + "\n", encoding="utf-8")
            tel = ah.build_diff_audio_telemetry(jsonl, out)
            self.assertEqual(tel["armed_frames"], 20)
            self.assertEqual(len(tel["rpm_series"]), 20)
            self.assertNotIn(7777.0, tel["rpm_series"])
            self.assertAlmostEqual(tel["skip_time_s"], 0.6, places=2)
            # NC: Paused rows (FocusCar gain == 0) MUST have rpm masked to 0.0, not frozen 1905.
            self.assertEqual(tel["rpm_series"][-1], 0.0)
            # Midpoint in uniform wall-clock time (t ~ 0.5s) should track ~3000 RPM, not 100 Hz row index!
            self.assertGreater(tel["rpm_series"][10], 2500.0)

    def test_self_test_green_and_red_negative_controls(self) -> None:
        res = subprocess.run(
            [sys.executable, str(TOOLS_DIR / "run-fh2-audio-parity.py"), "--self-test"],
            capture_output=True, text=True,
        )
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
        self.assertIn("self-test PASSED", res.stdout)


if __name__ == "__main__":
    unittest.main()
