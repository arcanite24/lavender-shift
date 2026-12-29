#!/usr/bin/env python3
"""Unit tests for tools/run-ui4-multiframe-oracle.py."""
from __future__ import annotations

import importlib.util
import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

import numpy as np
from PIL import Image

TOOLS_DIR = Path(__file__).resolve().parents[1]
REPO_ROOT = TOOLS_DIR.parent


def _load_module():
    path = TOOLS_DIR / "run-ui4-multiframe-oracle.py"
    spec = importlib.util.spec_from_file_location("run_ui4_multiframe_oracle", path)
    assert spec and spec.loader
    mod = importlib.util.module_from_spec(spec)
    sys.modules["run_ui4_multiframe_oracle"] = mod
    spec.loader.exec_module(mod)
    return mod


MODULE = _load_module()


class TestUi4MultiframeOracle(unittest.TestCase):
    def test_build_render_test_command_uses_lavender_cvars(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            cmd = MODULE.build_render_test_command(
                root / "s.fh2test",
                root / "seed",
                root / "run",
                root / "build",
                root / "ui4_dump",
                compare_mode=5,
                native_elide=False,
            )
            self.assertEqual(Path(cmd[1]).name, "run-fh2-render-test.py")
            self.assertIn("--no-performance-gate", cmd)
            self.assertIn("--game-argument=--lavender_native_renderer=native", cmd)
            self.assertIn("--game-argument=--lavender_native_renderer_quality=4", cmd)
            self.assertIn("--game-argument=--lavender_native_renderer_compare=5", cmd)
            self.assertIn("--game-argument=--lavender_native_renderer_bypass_stage=4", cmd)
            self.assertIn("--game-argument=--lavender_ui4_passive_capture=true", cmd)
            self.assertIn("--game-argument=--lavender_ui4_native_elide=false", cmd)
            self.assertTrue(
                any(arg.startswith("--game-argument=--lavender_ui4_dump_dir=") for arg in cmd)
            )

    def test_load_capture_source_frames_parses_fh2_capture_events(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            ev_log = Path(td) / "session.jsonl"
            ev_log.write_text(
                "\n".join([
                    json.dumps({"event": "fh2.render_test.configured", "captures": "2"}),
                    json.dumps({
                        "event": "fh2.render_test.capture",
                        "name": "hud_parked",
                        "frame": "960",
                        "trigger_source_frame": "1420",
                    }),
                    json.dumps({
                        "event": "fh2.render_test.capture",
                        "name": "hud_drive",
                        "frame": "1260",
                        "trigger_source_frame": "1735",
                    }),
                ]) + "\n",
                encoding="utf-8",
            )
            mapping = MODULE._load_capture_source_frames(ev_log)
            self.assertEqual(mapping, {"hud_parked": 1420, "hud_drive": 1735})

    def test_resolve_stream_frame_handles_vdswap_minus_one_boundary(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            dump_dir = Path(td) / "dump"
            (dump_dir / "frame_0099").mkdir(parents=True)
            (dump_dir / "frame_0099" / "xenos_ui4_stream.json").write_text("{}", encoding="utf-8")
            native_stats = {99: {"frame": 99}}
            self.assertEqual(99, MODULE._resolve_stream_frame(100, dump_dir, native_stats))

    def test_build_native_stream_negative_controls_never_pass_silently(self) -> None:
        base_x = {
            "abi_version": 1,
            "frame_index": 42,
            "canvas": [1280, 720],
            "unresolved_textures": 0,
            "draws": [
                {
                    "opcode": "DRAW_FF_MESH",
                    "stages": [{"tex": {"kind": 1, "vfs_path": "HUD/Speedo.xds", "is_srgb": 1}}],
                },
                {"opcode": "DRAW_TEXT", "font_name": "Eurostile", "text": "120"},
                {"opcode": "DRAW_OVERLAY"},
            ],
        }
        # 1. Unresolved texture -> stage rewritten to kind=0 sentinel.
        n_tex = MODULE._build_native_stream_from_stats(
            base_x,
            {
                "frame": 42, "ff_mesh_draws": 1, "text_draws": 1, "overlay_draws": 1,
                "invalid_records": 0, "unresolved_textures": 1, "unresolved_fonts": 0,
            },
        )
        self.assertEqual(n_tex["draws"][0]["stages"][0]["tex"]["kind"], 0)
        self.assertEqual(n_tex["draws"][0]["stages"][0]["tex"]["vfs_path"], "<UNRESOLVED_IN_NATIVE>")

        # 2. Unresolved font -> font_name rewritten to sentinel.
        n_font = MODULE._build_native_stream_from_stats(
            base_x,
            {
                "frame": 42, "ff_mesh_draws": 1, "text_draws": 1, "overlay_draws": 1,
                "invalid_records": 0, "unresolved_textures": 0, "unresolved_fonts": 1,
            },
        )
        self.assertEqual(n_font["draws"][1]["font_name"], "<UNRESOLVED_IN_NATIVE>")

        # 3. Dropped draw + invalid wire record -> mismatching opcodes/counts.
        n_drop = MODULE._build_native_stream_from_stats(
            base_x,
            {
                "frame": 42, "ff_mesh_draws": 0, "text_draws": 1, "overlay_draws": 2,
                "invalid_records": 1, "unresolved_textures": 0, "unresolved_fonts": 0,
            },
        )
        opcodes = [d["opcode"] for d in n_drop["draws"]]
        self.assertEqual(opcodes, ["DRAW_TEXT", "DRAW_OVERLAY", "DRAW_OVERLAY", "INVALID_WIRE_RECORD"])

    def test_offline_self_test_passes_end_to_end(self) -> None:
        proc = subprocess.run(
            [sys.executable, str(TOOLS_DIR / "run-ui4-multiframe-oracle.py"), "--offline-self-test"],
            capture_output=True,
            text=True,
            check=False,
        )
        self.assertEqual(proc.returncode, 0, proc.stdout + "\n" + proc.stderr)
        self.assertIn("ALL PASS", proc.stdout)


if __name__ == "__main__":
    unittest.main()
