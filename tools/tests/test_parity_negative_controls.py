#!/usr/bin/env python3
"""Unit & Visual Negative Control tests (NC-V1..NC-V6 + hitch & zero-false-pass exit gates)."""
from __future__ import annotations

import copy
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
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

import parity_gates as pg


def _load_compare_module():
    path = TOOLS_DIR / "compare-native-renderer.py"
    spec = importlib.util.spec_from_file_location("compare_native_renderer", path)
    assert spec and spec.loader
    mod = importlib.util.module_from_spec(spec)
    sys.modules["compare_native_renderer"] = mod
    spec.loader.exec_module(mod)
    return mod


cnr = _load_compare_module()


class TestParityNegativeControlsV2(unittest.TestCase):
    def setUp(self) -> None:
        self.base_img, self.masks = pg._make_clean_synthetic_scene()
        self.base_g, self.base_n = pg._make_clean_synthetic_bundles()

    def test_clean_green_control_passes_all_levels(self) -> None:
        frame = cnr.score_pair(self.base_img, self.base_img.copy(), None, "clean_ctrl", guest_state=self.base_g)
        b = pg.evaluate_bundle_levels_1_to_3(
            self.base_g, self.base_n, frame_label="clean_ctrl", xenos_dump_present=True, require_xenos_dump=True
        )
        verdict = pg.evaluate_visual_and_runtime_gates(
            [frame], {"burst_count": 0}, {"max_steady_ms": 16.6}, None, [b], is_hud=False
        )
        self.assertTrue(verdict["passed"], verdict["failed_gates"])
        self.assertTrue(all(verdict["levels"].values()))

    def test_nc_v1_dropped_road_decal_draws(self) -> None:
        img = self.base_img.copy()
        img[self.masks["decal_stripes"]] = [68.0, 70.0, 74.0]
        n = copy.deepcopy(self.base_n)
        n["draws_summary"]["road_decal_draws"] = 0
        f = cnr.score_pair(
            self.base_img, img, None, "nc_v1", guest_state=self.base_g,
            explicit_masks={"road_decals": self.masks["decal_stripes"]},
        )
        b = pg.evaluate_bundle_levels_1_to_3(self.base_g, n, frame_label="nc_v1", xenos_dump_present=True, require_xenos_dump=True)
        v = pg.evaluate_visual_and_runtime_gates([f], {"burst_count": 0}, None, None, [b], is_hud=False)
        self.assertFalse(v["passed"])
        self.assertFalse(v["levels"]["level2_passed"])
        self.assertFalse(v["levels"]["level4_passed"])
        self.assertTrue(any(g["level"] == 2 and "road_decal" in g["gate"] for g in v["failed_gates"]), v["failed_gates"])
        self.assertTrue(any(g["level"] == 4 and "region_mask:road_decals" in g["gate"] for g in v["failed_gates"]), v["failed_gates"])

    def test_nc_v2_zero_car_cubemap_reflection(self) -> None:
        img = self.base_img.copy()
        img[self.masks["player_car"]] = [45.0, 12.0, 12.0]
        n = copy.deepcopy(self.base_n)
        n["draws_summary"]["car_cubemap_bound"] = False
        n["draws_summary"]["car_cubemap_luma"] = 0.0
        f = cnr.score_pair(self.base_img, img, None, "nc_v2", guest_state=self.base_g)
        b = pg.evaluate_bundle_levels_1_to_3(self.base_g, n, frame_label="nc_v2", xenos_dump_present=True, require_xenos_dump=True)
        v = pg.evaluate_visual_and_runtime_gates([f], {"burst_count": 0}, None, None, [b], is_hud=False)
        self.assertFalse(v["passed"])
        self.assertFalse(v["levels"]["level2_passed"])
        self.assertFalse(v["levels"]["level4_passed"])
        self.assertTrue(any(g["level"] == 2 and "car_cubemap" in g["gate"] for g in v["failed_gates"]), v["failed_gates"])
        self.assertTrue(any(g["level"] == 4 and "region_mask:player_car" in g["gate"] for g in v["failed_gates"]), v["failed_gates"])

    def test_nc_v3_shifted_exhaust_backfire_particles_2m(self) -> None:
        n = copy.deepcopy(self.base_n)
        n["entities"]["particle_emitters"][0]["pos"] = [100.0, 18.4, -49.2]
        f = cnr.score_pair(self.base_img, self.base_img.copy(), None, "nc_v3", guest_state=self.base_g)
        b = pg.evaluate_bundle_levels_1_to_3(self.base_g, n, frame_label="nc_v3", xenos_dump_present=True, require_xenos_dump=True)
        v = pg.evaluate_visual_and_runtime_gates([f], {"burst_count": 0}, None, None, [b], is_hud=False)
        self.assertFalse(v["passed"])
        self.assertFalse(v["levels"]["level1_passed"])
        self.assertTrue(any(g["level"] == 1 and "exhaust_backfire" in g["gate"] for g in v["failed_gates"]), v["failed_gates"])

    def test_nc_v4_zero_hud_minimap_ai_blips(self) -> None:
        hud_ref = np.zeros((256, 384, 3), dtype=np.float32)
        hud_ref[160:240, 280:360] = [240.0, 20.0, 100.0]
        hud_ref[170:235, 25:115] = [60.0, 60.0, 65.0]
        hud_ref[182:202, 42:62] = [255.0, 220.0, 30.0]
        hud_test = hud_ref.copy()
        hud_test[170:235, 25:115] = 0.0
        hud_test[170:190, 25:65] = [60.0, 60.0, 65.0]
        n = copy.deepcopy(self.base_n)
        n["hud"]["ai_blips"] = []
        f = cnr.score_hud_pair(hud_ref, hud_test, None, "nc_v4")
        b = pg.evaluate_bundle_levels_1_to_3(self.base_g, n, frame_label="nc_v4", xenos_dump_present=True, require_xenos_dump=True)
        v = pg.evaluate_visual_and_runtime_gates([f], {"burst_count": 0}, None, None, [b], is_hud=True)
        self.assertFalse(v["passed"])
        self.assertFalse(v["levels"]["level1_passed"])
        self.assertFalse(v["levels"]["level4_passed"])
        self.assertTrue(any(g["level"] == 1 and "hud_minimap_ai_blips" in g["gate"] for g in v["failed_gates"]), v["failed_gates"])
        self.assertTrue(any(g["level"] == 4 and "hud_minimap" in g["gate"] for g in v["failed_gates"]), v["failed_gates"])

    def test_nc_v5_plus20_luma_bias(self) -> None:
        img = np.clip(self.base_img + 20.0, 0.0, 255.0)
        n = copy.deepcopy(self.base_n)
        n["lighting_and_post"]["luma_bias_offset"] = 20.0
        f = cnr.score_pair(self.base_img, img, None, "nc_v5", guest_state=self.base_g)
        b = pg.evaluate_bundle_levels_1_to_3(self.base_g, n, frame_label="nc_v5", xenos_dump_present=True, require_xenos_dump=True)
        v = pg.evaluate_visual_and_runtime_gates([f], {"burst_count": 0}, None, None, [b], is_hud=False)
        self.assertFalse(v["passed"])
        self.assertFalse(v["levels"]["level3_passed"])
        self.assertFalse(v["levels"]["level4_passed"])
        self.assertTrue(any(g["level"] == 3 and "luma_bias" in g["gate"] for g in v["failed_gates"]), v["failed_gates"])
        self.assertTrue(any(g["level"] == 4 and g["gate"] == "luma_bias" for g in v["failed_gates"]), v["failed_gates"])

    def test_nc_v6_firefly_1pct_spike(self) -> None:
        rng = np.random.default_rng(99)
        bursts = {}
        for k in range(4):
            n_img = self.base_img.copy()
            if k % 2 == 1:
                n_img[rng.random(self.base_img.shape[:2]) < 0.012] = 255.0
            bursts[f"burst_road_f{k:02d}"] = (self.base_img, n_img)
        temp = cnr.score_temporal_bursts(bursts)
        f = cnr.score_pair(self.base_img, self.base_img.copy(), None, "nc_v6", guest_state=self.base_g)
        b = pg.evaluate_bundle_levels_1_to_3(self.base_g, self.base_n, frame_label="nc_v6", xenos_dump_present=True, require_xenos_dump=True)
        v = pg.evaluate_visual_and_runtime_gates([f], temp, None, None, [b], is_hud=False)
        self.assertFalse(v["passed"])
        self.assertTrue(any(g["level"] == 4 and g["gate"] == "firefly_spike_pct" for g in v["failed_gates"]), v["failed_gates"])

    def test_hitch_gate_catches_jsonl_freeze_over_50ms(self) -> None:
        with tempfile.TemporaryDirectory(prefix="hitch_test_") as td:
            state_dir = Path(td)
            logs = state_dir / "user" / "logs"
            logs.mkdir(parents=True)
            (logs / "session.jsonl").write_text(
                json.dumps({"event": "perf.hitch", "frame_seq": 60, "frame_ms": 220.0, "culprit": "boot"}) + "\n"
                + json.dumps({"event": "perf.hitch", "frame_seq": 450, "frame_ms": 3400.5, "culprit": "streaming_stall"}) + "\n",
                encoding="utf-8",
            )
            jh = pg.parse_jsonl_hitches(state_dir, boot_cutoff_seq=120)
            self.assertIsNotNone(jh)
            assert jh is not None
            self.assertGreater(jh["max_steady_ms"], 3000.0)
            f = cnr.score_pair(self.base_img, self.base_img.copy(), None, "hitch_f", guest_state=self.base_g)
            v = pg.evaluate_visual_and_runtime_gates([f], {"burst_count": 0}, None, jh, [], is_hud=False)
            self.assertFalse(v["passed"])
            self.assertTrue(any(g["gate"] == "max_steady_ms_hitch" for g in v["failed_gates"]), v["failed_gates"])

    def test_fh2_camera_mode_enum_masks(self) -> None:
        # Verified FH2 TU2 camera_mode: 0=ChaseNear, 1=ChaseFar, 2=Cockpit, 3=Hood, 4=Bumper.
        m_chase_far = pg.build_semantic_region_masks(256, 384, "driving_far", guest_state={"camera_mode": 1})
        self.assertIn("player_car", m_chase_far)
        self.assertNotIn("cockpit", m_chase_far)
        m_cockpit = pg.build_semantic_region_masks(256, 384, "view_interior", guest_state={"camera_mode": 2})
        self.assertIn("cockpit", m_cockpit)
        self.assertNotIn("player_car", m_cockpit)
        m_hood = pg.build_semantic_region_masks(256, 384, "view_bonnet", guest_state={"camera_mode": 3})
        self.assertIn("player_car", m_hood)
        self.assertNotIn("cockpit", m_hood)
        m_bumper = pg.build_semantic_region_masks(256, 384, "view_low", guest_state={"camera_mode": 4})
        self.assertNotIn("player_car", m_bumper)
        self.assertNotIn("cockpit", m_bumper)

    def test_hitch_gate_separates_capture_stalls_but_fails_real_steady_hitch(self) -> None:
        with tempfile.TemporaryDirectory(prefix="hitch_cap_test_") as td:
            state_dir = Path(td)
            logs = state_dir / "user" / "logs"
            logs.mkdir(parents=True)
            (logs / "session.jsonl").write_text(
                json.dumps({"event": "perf.hitch", "frame_seq": 1228, "frame_ms": 705.5, "culprit": "xenos_decode"}) + "\n"
                + json.dumps({"event": "perf.hitch", "frame_seq": 1517, "frame_ms": 494.3, "culprit": "xenos_decode"}) + "\n"
                + json.dumps({"event": "perf.hitch", "frame_seq": 1620, "frame_ms": 22.0, "culprit": "none"}) + "\n",
                encoding="utf-8",
            )
            # Only pre-driving load (1228 < 1508) and sync capture stall (1517 within ±4 of 1515) -> steady stays <= 50ms!
            jh_clean = pg.parse_jsonl_hitches(
                state_dir, boot_cutoff_seq=1508, capture_frame_seqs=[1508, 1515, 1680], capture_window=4
            )
            assert jh_clean is not None
            self.assertEqual(jh_clean["capture_stall_events"], 1)
            self.assertGreater(jh_clean["max_capture_stall_ms"], 400.0)
            self.assertLessEqual(jh_clean["max_steady_ms"], 50.0)
            self.assertGreater(jh_clean["max_overall_ms"], 700.0)

            # Negative control: inject a REAL steady driving hitch (frame 1620, far from any capture!) -> MUST FAIL!
            (logs / "session.jsonl").write_text(
                json.dumps({"event": "perf.hitch", "frame_seq": 1517, "frame_ms": 494.3, "culprit": "xenos_decode"}) + "\n"
                + json.dumps({"event": "perf.hitch", "frame_seq": 1620, "frame_ms": 145.0, "culprit": "streaming_stall"}) + "\n",
                encoding="utf-8",
            )
            jh_bad = pg.parse_jsonl_hitches(
                state_dir, boot_cutoff_seq=1508, capture_frame_seqs=[1508, 1515, 1680], capture_window=4
            )
            assert jh_bad is not None
            self.assertGreater(jh_bad["max_steady_ms"], 140.0)
            f = cnr.score_pair(self.base_img, self.base_img.copy(), None, "hitch_steady", guest_state=self.base_g)
            v = pg.evaluate_visual_and_runtime_gates([f], {"burst_count": 0}, None, jh_bad, [], is_hud=False)
            self.assertFalse(v["passed"])
            self.assertTrue(any(g["gate"] == "max_steady_ms_hitch" for g in v["failed_gates"]), v["failed_gates"])

    def test_lockstep_rejects_unprimed_1280x720_single_frame(self) -> None:
        with tempfile.TemporaryDirectory(prefix="lockstep_unprimed_") as td:
            tmp = Path(td)
            lock_dir = tmp / "lockstep"
            lock_dir.mkdir()
            out_dir = tmp / "out"
            # Single 1280x720 (16:9) frame MUST fail lockstep integrity instead of silently splitting in half!
            single = np.full((720, 1280, 3), 120, dtype=np.uint8)
            Image.fromarray(single, mode="RGB").save(lock_dir / "parked.png")
            res = subprocess.run(
                [sys.executable, str(TOOLS_DIR / "compare-native-renderer.py"),
                 "--lockstep-dir", str(lock_dir), "--out-dir", str(out_dir)],
                capture_output=True, text=True,
            )
            self.assertEqual(res.returncode, 2, res.stdout + res.stderr)
            rep = json.loads((out_dir / "parity_report.json").read_text(encoding="utf-8"))
            self.assertFalse(rep["passed"])
            self.assertFalse(rep["integrity"]["integrity_ok"])
            self.assertTrue(
                any("unprimed_single_frame_lockstep" in f for f in rep["integrity"]["failures"]),
                rep["integrity"]["failures"],
            )

    def test_cli_exits_nonzero_on_red_frame_and_writes_report(self) -> None:
        with tempfile.TemporaryDirectory(prefix="cli_red_test_") as td:
            tmp = Path(td)
            lock_dir = tmp / "lockstep"
            lock_dir.mkdir()
            out_dir = tmp / "out"
            # Side-by-side 2xW image with +25 luma bias -> MUST exit 2 and still write parity_report.json!
            ref = self.base_img.astype(np.uint8)
            tst = np.clip(self.base_img + 25.0, 0, 255).astype(np.uint8)
            sbs = np.concatenate([ref, tst], axis=1)
            Image.fromarray(sbs, mode="RGB").save(lock_dir / "parked.png")
            res = subprocess.run(
                [sys.executable, str(TOOLS_DIR / "compare-native-renderer.py"),
                 "--lockstep-dir", str(lock_dir), "--out-dir", str(out_dir)],
                capture_output=True, text=True,
            )
            self.assertEqual(res.returncode, 2, res.stdout + res.stderr)
            rep = json.loads((out_dir / "parity_report.json").read_text(encoding="utf-8"))
            self.assertFalse(rep["passed"])
            self.assertFalse(rep["gates"]["passed"])


if __name__ == "__main__":
    unittest.main()
