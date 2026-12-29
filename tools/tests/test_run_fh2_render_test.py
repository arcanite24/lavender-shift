#!/usr/bin/env python3
"""Unit tests for tools/run-fh2-render-test.py."""
from __future__ import annotations

import argparse
import csv
import hashlib
import importlib.util
import json
import os
import shutil
import struct
import sys
import tempfile
import unittest
from pathlib import Path

TOOLS_DIR = Path(__file__).resolve().parents[1]
REPO_ROOT = TOOLS_DIR.parent


def _load_module():
    path = TOOLS_DIR / "run-fh2-render-test.py"
    spec = importlib.util.spec_from_file_location("run_fh2_render_test", path)
    assert spec and spec.loader
    mod = importlib.util.module_from_spec(spec)
    sys.modules["run_fh2_render_test"] = mod
    spec.loader.exec_module(mod)
    return mod


MODULE = _load_module()


class TestRunFh2RenderTest(unittest.TestCase):
    def test_all_existing_parity_scenarios_parse(self) -> None:
        parity_dir = REPO_ROOT / "config" / "render-tests" / "parity"
        scripts = sorted(parity_dir.glob("*.fh2test"))
        self.assertGreaterEqual(len(scripts), 7)
        for script in scripts:
            with self.subTest(script=script.name):
                captures, stop, *_ = MODULE.parse_scenario(script)
                self.assertTrue(captures)
                self.assertGreater(stop, captures[-1][0])

    def test_parses_strict_scenario_directives_and_commands(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            path = Path(td) / "test.fh2test"
            path.write_text(
                "lavender-shift-fh2-render-test-v1\n"
                "# clock-hz 60\n"
                "# expect-image scene 3 8 0.1\n"
                "# expect-performance 50000 55 27 31\n"
                "# expect-distinct-presentation 55\n"
                "# expect-simulation-time 0.9 1.1 0\n"
                "# expect-capture-mae scene later 0\n"
                "# expect-race-hud scene\n"
                "# expect-race-hud-any scene later\n"
                "input 0 0000 0 0 0 0 0 0\n"
                "wait 5 600 freeroam\n"
                "hostkey 6 f5\n"
                "hostclick 7 left 300 200\n"
                "xamdialog 8 message\n"
                "cvar 9 lavender_cheat_time_of_day 12\n"
                "cvar 9 hud_hidden false\n"
                "audiocapture 9\n"
                "mark 10\n"
                "mark 11\n"
                "mark 12\n"
                "scanpoke 13 0.0 100.0 5.0 0.01 10.0 0 4\n"
                "snapshot 14 s0\n"
                "poke 15 0C19DCAC 0.5\n"
                "capture 20 scene\n"
                "capture 25 later\n"
                "stop 30\n",
                encoding="utf-8",
            )
            (
                captures,
                stop,
                images,
                performance,
                distinct,
                sim_time,
                capture_mae,
                race_hud,
                race_hud_any,
            ) = MODULE.parse_scenario(path)
            self.assertEqual([(20, "scene"), (25, "later")], captures)
            self.assertEqual(30, stop)
            self.assertEqual({"scene": (3.0, 8.0, 0.1)}, images)
            self.assertEqual((50000.0, 55.0, 27.0, 31.0), performance)
            self.assertEqual(55.0, distinct)
            self.assertEqual((0.9, 1.1, 0), sim_time)
            self.assertEqual([("scene", "later", 0.0)], capture_mae)
            self.assertEqual({"scene"}, race_hud)
            self.assertEqual([{"scene", "later"}], race_hud_any)

    def test_rejects_malformed_scenarios(self) -> None:
        header = MODULE.HEADER + "\ninput 0 0000 0 0 0 0 0 0\n"
        tail = "capture 20 shot\nstop 30\n"
        bad_bodies = [
            "wait 10 0 vehicle\n",
            "wait 10 600 teleport\n",
            "wait 10 600 vehicle-moved 0\n",
            "hostkey 5 unknownkey\n",
            "hostkey 5 f6\nhostkey 5 enter\n",
            "hostclick 5 middle 1 1\n",
            "hostclick 5 left 1280 1\n",
            "xamdialog 5 bogus\n",
            "snapshot 5 ../escape\n",
            "poke 5 20000000 1.0\n",
            "scanpoke 5 10.0 1.0 2.0\n",
            "mark 5\nmark 5\n",
        ]
        with tempfile.TemporaryDirectory() as td:
            script = Path(td) / "bad.fh2test"
            for body in bad_bodies:
                with self.subTest(body=body.strip()):
                    script.write_text(header + body + tail, encoding="utf-8")
                    with self.assertRaises(ValueError):
                        MODULE.parse_scenario(script)
            # Non-zero initial input must fail.
            script.write_text(
                MODULE.HEADER + "\ninput 1 0000 0 0 0 0 0 0\n" + tail,
                encoding="utf-8",
            )
            with self.assertRaisesRegex(ValueError, "frame 0"):
                MODULE.parse_scenario(script)

    def test_prepare_isolated_state_hardlinks_dlc_and_mods_and_copies_saves(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            source, destination = root / "seed", root / "run.state"
            dlc_dir = source / "user/0000000000000000/4D530AA4/00000002/PKG/Media"
            dlc_dir.mkdir(parents=True)
            (dlc_dir / "offer.bin").write_bytes(b"dlc-bytes")
            mod_dir = source / "mods/sample_mod"
            mod_dir.mkdir(parents=True)
            (mod_dir / "mod.bin").write_bytes(b"mod-bytes")
            prof_dir = source / "user/B13EBABEBABEBABE/4D530AA4/00000001/ForzaProfile"
            prof_dir.mkdir(parents=True)
            (prof_dir / "ForzaProfile").write_bytes(b"save-bytes")
            (source / "user/cache").mkdir(parents=True)
            (source / "user/cache/ignored.bin").write_bytes(b"cache")
            (source / "user/logs").mkdir(parents=True)
            (source / "user/logs/old.jsonl").write_text("{}\n", encoding="utf-8")
            (source / "config").mkdir(parents=True)
            (source / "config/lavender_shift.toml").write_text("mnk_mode = true\n", encoding="utf-8")
            (source / "dlc/staging-tmp").mkdir(parents=True)
            (source / "dlc/staging-tmp/x.stfs").write_bytes(b"scratch")
            (source / "dlc/PKG.json").write_bytes(b"record")

            user_root = MODULE.prepare_isolated_state(source, destination)
            self.assertEqual(user_root, (destination / "user").resolve())

            linked_dlc = destination / "user/0000000000000000/4D530AA4/00000002/PKG/Media/offer.bin"
            self.assertTrue(os.path.samefile(linked_dlc, dlc_dir / "offer.bin"))
            linked_mod = destination / "mods/sample_mod/mod.bin"
            self.assertTrue(os.path.samefile(linked_mod, mod_dir / "mod.bin"))
            copied_save = destination / "user/B13EBABEBABEBABE/4D530AA4/00000001/ForzaProfile/ForzaProfile"
            self.assertEqual(copied_save.read_bytes(), b"save-bytes")
            self.assertFalse(os.path.samefile(copied_save, prof_dir / "ForzaProfile"))
            self.assertFalse((destination / "user/cache").exists())
            self.assertFalse((destination / "user/logs").exists())
            self.assertFalse((destination / "dlc/staging-tmp").exists())
            self.assertTrue((destination / "dlc/PKG.json").is_file())
            self.assertTrue((destination / "user/config/lavender_shift.toml").is_file())

            cfg = MODULE.run_config(destination)
            self.assertEqual(cfg, {"mnk_mode": True})

    @unittest.skipUnless(sys.platform == "win32", "Windows long DLC path test")
    def test_private_state_copies_deep_dlc_paths(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            relative = Path("user/0000000000000000/4D530AA4/00000002") / ("A" * 42)
            relative /= Path("Media/DLCZips/1600_pri_65/Media/UI/Textures") / ("localized-" * 8)
            source = root / "source"
            destination = root / "private-run-state"
            try:
                member = Path("\\\\?\\" + str(source / relative / "icon.bin"))
                member.parent.mkdir(parents=True)
                member.write_bytes(b"fh2 asset")
                MODULE.prepare_isolated_state(source, destination)
                copied = Path("\\\\?\\" + str(destination / relative / "icon.bin"))
                self.assertGreater(len(str(copied)), 260)
                self.assertEqual(b"fh2 asset", copied.read_bytes())
            finally:
                for tree in (source, destination):
                    extended = Path("\\\\?\\" + str(tree))
                    if extended.exists():
                        shutil.rmtree(extended)

    def test_build_provenance_hashes_exe_and_checks_record(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            bdir = Path(td)
            exe_name = "lavender_shift.exe" if sys.platform == "win32" else "lavender_shift"
            exe = bdir / exe_name
            payload = b"MZ-fake-lavender-binary"
            exe.write_bytes(payload)
            expected_sha = hashlib.sha256(payload).hexdigest().upper()
            (bdir / "lavender_shift_build.json").write_text(
                json.dumps({"executable_sha256": expected_sha, "commit": "abc123"}),
                encoding="utf-8",
            )
            prov = MODULE.build_provenance(bdir, "Release")
            self.assertEqual(prov["executable_sha256"], expected_sha)
            self.assertTrue(prov["record_matches_executable"])

            (bdir / "lavender_shift_build.json").write_text(
                json.dumps({"executable_sha256": "0" * 64}),
                encoding="utf-8",
            )
            prov2 = MODULE.build_provenance(bdir, "Release")
            self.assertFalse(prov2["record_matches_executable"])

    def test_seed_vulkan_shader_storage_and_stage_pack(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            source = root / "seed"
            shareable = source / "user" / "cache" / "shaders" / "shareable"
            shareable.mkdir(parents=True)
            (shareable / "4D530AA4.xsh").write_bytes(b"ucode")
            (shareable / "4D530AA4.fbo.vk.xpso").write_bytes(b"vk")
            (shareable / "4D530AA4.fbo.vk.signs.xpso").write_bytes(b"signs")
            (shareable / "4D530AA4.fbo.aot.xpso").write_bytes(b"aot")
            (shareable / "4D530AA4.rtv.d3d12.xpso").write_bytes(b"skip-me")
            drv = shareable.parent / "4D530AA4.vkpipelinecache.10DE_0001.bin"
            drv.write_bytes(b"driver")

            dest = root / "run.state"
            (dest / "user").mkdir(parents=True)
            copied = MODULE.seed_vulkan_shader_storage(source, dest)
            self.assertEqual(
                [
                    "4D530AA4.fbo.aot.xpso",
                    "4D530AA4.fbo.vk.signs.xpso",
                    "4D530AA4.fbo.vk.xpso",
                    "4D530AA4.xsh",
                    drv.name,
                ],
                copied,
            )
            self.assertFalse((dest / "user/cache/shaders/shareable/4D530AA4.rtv.d3d12.xpso").exists())

            # Stage a PNSP shader pack header -> resolves to FH2 title ID 4D530AA4.
            pack = root / "sample.pnsp"
            hdr = MODULE.PNSP_HEADER.pack(
                MODULE.PNSP_MAGIC, 3, 0, 0, 0, 0, 0, 0, b"\x00" * 32,
                0, 0, 2, 0x01, 0x03, 2, 2, 0,
            )
            pack.write_bytes(hdr)
            staged = MODULE.stage_shader_pack(pack, dest)
            self.assertEqual(staged.name, "4D530AA4.fh1-native-v3.vulkan.01.03.2x2.pnsp")
            self.assertTrue(staged.is_file())

    def test_disc_corpus_and_shader_capture_summary(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            with self.assertRaises(ValueError):
                MODULE.resolve_disc_shader_corpus(root)
            (root / "ucode").mkdir()
            (root / "ucode" / "ps.bin").write_bytes(b"bin")
            self.assertEqual((root / "ucode").resolve(), MODULE.resolve_disc_shader_corpus(root))
            (root / "corpus.blob").write_bytes(b"blob")
            self.assertEqual(root.resolve(), MODULE.resolve_disc_shader_corpus(root))

        events = [
            {
                "event": "native_renderer.shader_capture.summary",
                "entries": "2",
                "bytes": "1024",
                "duplicate_callbacks": "1",
                "rejected_callbacks": "0",
            }
        ]
        self.assertEqual(2, MODULE.shader_capture_summary(events, False)["entries"])
        with self.assertRaisesRegex(RuntimeError, "2 runtime translation misses"):
            MODULE.shader_capture_summary(events, True)

    def test_ppm_baseline_comparison_and_pose_comparison(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            hdr = b"P6\n2 2\n255\n"
            base = root / "base.ppm"
            cand_ok = root / "ok.ppm"
            cand_bad = root / "bad.ppm"
            base.write_bytes(hdr + bytes([10, 20, 30, 100, 110, 120, 200, 210, 220, 50, 60, 70]))
            cand_ok.write_bytes(hdr + bytes([11, 20, 30, 100, 111, 120, 200, 210, 221, 50, 60, 70]))
            cand_bad.write_bytes(hdr + bytes([250, 250, 250] * 4))

            rep_ok = MODULE.compare_ppm_images(cand_ok, base, (5.0, 10.0, 0.25), root / "ok.json")
            self.assertTrue(rep_ok["passed"])
            self.assertTrue((root / "ok.json").is_file())

            rep_bad = MODULE.compare_ppm_images(cand_bad, base, (5.0, 10.0, 0.25))
            self.assertFalse(rep_bad["passed"])
            self.assertFalse(rep_bad["checks"]["mean_absolute_error"])

        with self.assertRaisesRegex(ValueError, "--record-baseline"):
            MODULE.require_image_reference({"scene": (1.0, 2.0, 0.1)}, None, False)
        MODULE.require_image_reference({"scene": (1.0, 2.0, 0.1)}, None, True)

        baseline = [{"frame": 60, "vehicle_pose": {"x": 1.0, "y": 2.0, "z": 3.0}}]
        candidate = [{"frame": 60, "vehicle_pose": {"x": 1.3, "y": 2.4, "z": 3.0}}]
        self.assertEqual(
            [{"frame": 60, "distance": 0.5}],
            MODULE.compare_vehicle_poses(candidate, baseline, 0.51),
        )
        with self.assertRaisesRegex(RuntimeError, "differs by"):
            MODULE.compare_vehicle_poses(candidate, baseline, 0.49)

    def test_perf_csv_summary_and_gates(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            csv_path = Path(td) / "test.perf.csv"
            fields = [
                "frame_time_us", "fps", "draw_calls", "command_buffer_stalls",
                "texture_cache_hits", "texture_cache_misses",
                "pipeline_cache_hits", "pipeline_cache_misses",
                "guest_vblank_count", "guest_vblank_delta_ns",
                "simulation_tick_count", "source_frame_count",
                "present_count", "present_delta_ns", "present_queue_depth",
                "present_deadline_misses", "duplicate_present_count", "dropped_present_count",
                "simulation_time_ns", "simulation_delta_invalid",
            ]
            with csv_path.open("w", newline="", encoding="utf-8") as f:
                w = csv.DictWriter(f, fieldnames=fields)
                w.writeheader()
                # Init row with frame_time_us == 0 should be ignored.
                w.writerow({k: 0 for k in fields})
                for _ in range(10):
                    w.writerow({
                        "frame_time_us": 16667,
                        "fps": 60,
                        "draw_calls": 0,
                        "command_buffer_stalls": 0,
                        "texture_cache_hits": 10,
                        "texture_cache_misses": 0,
                        "pipeline_cache_hits": 5,
                        "pipeline_cache_misses": 0,
                        "guest_vblank_count": 1,
                        "guest_vblank_delta_ns": 16666667,
                        "simulation_tick_count": 1,
                        "source_frame_count": 1,
                        "present_count": 1,
                        "present_delta_ns": 16666667,
                        "present_queue_depth": 1,
                        "present_deadline_misses": 0,
                        "duplicate_present_count": 0,
                        "dropped_present_count": 0,
                        "simulation_time_ns": 16667000,
                        "simulation_delta_invalid": 0,
                    })
            perf = MODULE.summarize_performance(csv_path)
            self.assertEqual(perf["frames"]["sample_count"], 10)
            self.assertAlmostEqual(perf["frames"]["frame_time_us"]["median"], 16667.0)
            self.assertAlmostEqual(perf["presentation"]["cadence_hz"]["present"], 59.999, places=2)
            self.assertAlmostEqual(perf["presentation"]["simulation_time"]["wall_time_ratio"], 1.0, places=3)

            MODULE.evaluate_performance_gates(perf, (25000.0, 55.0, 55.0, 65.0), 55.0, (0.9, 1.1, 0))
            with self.assertRaisesRegex(RuntimeError, "median frame time"):
                MODULE.evaluate_performance_gates(perf, (10000.0, 55.0, 55.0, 65.0), None, None)
            # --no-performance-gate suppresses failure.
            MODULE.evaluate_performance_gates(
                perf, (10000.0, 55.0, 55.0, 65.0), None, None, no_performance_gate=True
            )

    def test_pass_family_and_low_spec_helpers(self) -> None:
        line = (
            "FH2 V5 pass family FA79E5778D949D02: attachment 4A23C979E555853F, "
            "first family B45B38234A27121C, first draw 39E7407EABA44369, "
            "copy 0000000000000000, samples 12, draws 87-121 (average 103), "
            "total 20280000 ns, average 1690000 ns, maximum 2000000 ns"
        )
        fams = MODULE.parse_pass_families(line)
        self.assertEqual(len(fams), 1)
        self.assertEqual(fams[0]["family"], "FA79E5778D949D02")
        self.assertEqual(fams[0]["average_ns"], 1690000)

        self.assertEqual(MODULE.parse_cpu_list("0,2,4-6"), [0, 2, 4, 5, 6])
        for bad in ("3-1", "64", "-1", "abc"):
            with self.assertRaises(ValueError):
                MODULE.parse_cpu_list(bad)

        plain = argparse.Namespace(host_cpus=None, sibling_load=None, vram_balloon_gb=None, build_directory=None)
        with MODULE.LowSpecSimulation(plain) as sim:
            self.assertIsNone(sim.summary())
        cpus = argparse.Namespace(host_cpus="0-7", sibling_load=None, vram_balloon_gb=None, build_directory=None)
        with MODULE.LowSpecSimulation(cpus) as sim:
            self.assertEqual(sim.summary()["kind"], "sensitivity")

    def test_backward_compatible_cli_parsing(self) -> None:
        parser = MODULE.build_arg_parser()
        # Exact invocation shape used by compare-native-renderer.py & run-fh2-audio-parity.py.
        args = parser.parse_args([
            "config/render-tests/parity/suite_01_freeroam_cameras.fh2test",
            "--build-directory", "out/build/win-amd64-release",
            "--state-root", ".local/render-seeds/fh2-freeroam",
            "--output", ".local/out",
            "--timeout", "240",
            "--game-argument=--lavender_native_renderer=native",
            "--game-argument=--lavender_native_renderer_compare=3",
        ])
        self.assertEqual(args.timeout, 240)
        self.assertEqual(len(args.game_argument), 2)
        self.assertFalse(args.null_gpu)
        self.assertFalse(args.no_performance_gate)


if __name__ == "__main__":
    unittest.main()
