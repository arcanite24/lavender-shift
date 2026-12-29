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
            self.assertIn("--game-argument=--lavender_native_audio=true", cmd_n)
            self.assertTrue(any(a.startswith("--game-argument=--lavender_audio_dump_wav=") for a in cmd_o))
            self.assertTrue(any(a.startswith("--game-argument=--lavender_audio_stem_log=") for a in cmd_n))

    def test_self_test_green_and_red_negative_controls(self) -> None:
        res = subprocess.run(
            [sys.executable, str(TOOLS_DIR / "run-fh2-audio-parity.py"), "--self-test"],
            capture_output=True, text=True,
        )
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
        self.assertIn("self-test PASSED", res.stdout)


if __name__ == "__main__":
    unittest.main()
