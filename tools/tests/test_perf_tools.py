"""Unit tests for Wave 2.6 performance, profiling, replay, route, and crash tools."""

from __future__ import annotations

import argparse
import importlib.util
import json
import os
import struct
import tempfile
import unittest
import zipfile
from datetime import datetime, timezone
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
TOOLS_DIR = Path(__file__).resolve().parents[1]


def _load(filename: str, name: str):
    spec = importlib.util.spec_from_file_location(name, TOOLS_DIR / filename)
    module = importlib.util.module_from_spec(spec)
    assert spec.loader is not None
    spec.loader.exec_module(module)
    return module


STARTUP = _load("summarize-startup.py", "summarize_startup")
DRIVE_WINDOW = _load("summarize-drive-window.py", "summarize_drive_window")
INRUN_AB = _load("summarize-inrun-ab.py", "summarize_inrun_ab")
REPLAY_AB = _load("summarize-replay-ab.py", "summarize_replay_ab")
CRITICAL_PATH = _load("summarize-critical-path-trace.py", "summarize_critical_path_trace")
LOW_SPEC = _load("summarize-low-spec.py", "summarize_low_spec")
MEM_LEDGER = _load("summarize-memory-ledger.py", "summarize_memory_ledger")
THREAD_SAMPLES = _load("summarize-thread-samples.py", "summarize_thread_samples")
CPU_HOTSPOTS = _load("summarize-cpu-hotspots.py", "summarize_cpu_hotspots")
SUBSYSTEM_CPU = _load("subsystem-cpu.py", "subsystem_cpu")
MAP_LINES = _load("map-generated-lines.py", "map_generated_lines")
PROC_MEM = _load("measure-process-memory.py", "measure_process_memory")
TEST_REPLAYS = _load("test-fh2-frame-replays.py", "test_fh2_frame_replays")
BENCH_RENDERINGS = _load("benchmark-fh2-renderings.py", "benchmark_fh2_renderings")
CLOCK_CHECK = _load("check-fh2-render-test-clock.py", "check_fh2_render_test_clock")
MAKE_AB = _load("make-ab-route.py", "make_ab_route")
COLLECT_SESSION = _load("collect-recomp-session.py", "collect_recomp_session")
CHECK_EXP = _load("check-recomp-experiment.py", "check_recomp_experiment")
SETTINGS_GATE = _load("check-fh2-settings-gate.py", "check_fh2_settings_gate")
CRASH = _load("lavender_crash.py", "lavender_crash")


class PerfAndCliToolsTests(unittest.TestCase):
    def setUp(self) -> None:
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.tmp = Path(tmp.name)

    def test_summarize_startup_milestones(self) -> None:
        log = self.tmp / "runtime.log"
        log.write_text(
            "[2026-12-01 10:00:00.000] {\"event\":\"runtime.setup.begin\"}\n"
            "[2026-12-01 10:00:00.250] Guest memory arena mapped: virtual base 0x100000000, physical base 0x200000000\n"
            "[2026-12-01 10:00:00.500] Function table initialized for module: code=82000000-83000000, image=82000000-83500000\n"
            "[2026-12-01 10:00:01.000] {\"event\":\"xex.loaded\"}\n"
            "[2026-12-01 10:00:01.200] {\"event\":\"runtime.setup.complete\"}\n"
            "[2026-12-01 10:00:01.400] Guest thread Main XThread\n"
            "[2026-12-01 10:00:01.500] M2_TRACE import.first\n"
            "[2026-12-01 10:00:02.000] Guest thread Guest 823FDD80\n"
            "[2026-12-01 10:00:03.500] {\"event\":\"opening_movie.opened\"}\n",
            encoding="utf-8",
        )
        m = STARTUP.milestones(log)
        self.assertAlmostEqual(m["setup begin"], 0.0)
        self.assertAlmostEqual(m["arena mapped"], 0.25)
        self.assertAlmostEqual(m["simulation thread"], 2.0)
        self.assertAlmostEqual(m["opening movie"], 3.5)

    def test_summarize_drive_window(self) -> None:
        perf = self.tmp / "run.perf.csv"
        perf.write_text(
            "source_frame_count,frame_time_us,simulation_time_ns,simulation_tick_count\n"
            "0,0,0,0\n"
            "1,16000,16000000,1\n"
            "1,17000,16000000,1\n"
            "1,18000,16000000,1\n"
            "1,19000,16000000,1\n",
            encoding="utf-8",
        )
        events = self.tmp / "run.jsonl"
        events.write_text(
            json.dumps({
                "event": "fh2.render_test.capture",
                "name": "race-moving",
                "vehicle_pose_valid": "1",
                "trigger_output_frame": "1",
                "vehicle_x": "0.0", "vehicle_y": "0.0", "vehicle_z": "0.0",
            }) + "\n" + json.dumps({
                "event": "fh2.render_test.capture",
                "name": "race-sustained",
                "vehicle_pose_valid": "1",
                "trigger_output_frame": "4",
                "vehicle_x": "30.0", "vehicle_y": "40.0", "vehicle_z": "0.0",
            }) + "\n",
            encoding="utf-8",
        )
        res = DRIVE_WINDOW.summarize(perf, events, "race-moving", "race-sustained")
        self.assertEqual(res["samples"], 3)
        self.assertEqual(res["distance_m"], 50.0)
        self.assertEqual(res["median_frame_time_us"], 17000)

    def test_summarize_inrun_ab_cancels_linear_drift(self) -> None:
        # Three alternating windows A(0), B(1), A(0) with +2 ms linear drift per window
        # and a +1.0 ms true side-1 effect -> block diff MUST be exactly +1.0 ms.
        rows = []
        for idx, (side, val_us) in enumerate([(0, 10000), (1, 13000), (0, 14000)]):
            for _ in range(10):
                rows.append({"aa_toggle": str(side), "frame_time_us": str(val_us)})
        found = INRUN_AB.windows(rows, settle=2)
        means = INRUN_AB.window_means(found, ["frame_time_us"])
        blocks = INRUN_AB.block_differences(means, ["frame_time_us"])
        summary = INRUN_AB.summarize(means, blocks, ["frame_time_us"])
        self.assertEqual(len(blocks), 1)
        self.assertAlmostEqual(summary["frame_time_us"]["difference"], 1.0, places=4)

    def test_summarize_replay_ab_route_classification(self) -> None:
        route = self.tmp / "ab.fh2test"
        route.write_text(
            "lavender-shift-fh2-render-test-v1\n"
            "cvar 120 gpu_buffer_replay false\n"
            "cvar 200 gpu_buffer_replay true\n"
            "stop 300\n",
            encoding="utf-8",
        )
        toggles = REPLAY_AB.route_toggles(route)
        rows = [
            {
                "draw_calls": "6000",
                "frame_time_us": "16000",
                "gpu_recorder_cpu_ns": "3000000",
                "gpu_recorder_busy_ns": "3500000",
                "gpu_decoder_cpu_ns": "2000000",
                "fh2_title_thread_cpu_time_ns": "4000000",
                "replay_draws": "0",
                "replay_fallbacks": "0",
            }
            for _ in range(260)
        ]
        on, off = REPLAY_AB.classify_by_route(rows, toggles)
        self.assertGreater(len(on), 0)
        self.assertGreater(len(off), 0)
        s = REPLAY_AB.summarize(on)
        assert s is not None
        self.assertEqual(s["title_cpu_ms"], 4.0)

    def test_summarize_critical_path_trace(self) -> None:
        log = self.tmp / "cp.log"
        evts = [
            {"event": "source_frame", "time_ns": 10_000_000, "thread": 1, "source_frame": 1, "value0": 0, "value1": 0, "value2": 0},
            {"event": "title_emitter", "time_ns": 11_000_000, "thread": 1, "source_frame": 1, "value0": 3_000_000, "value1": 0, "value2": 0},
            {"event": "submission_begin", "time_ns": 12_000_000, "thread": 2, "source_frame": 1, "value0": 1, "value1": 0, "value2": 0},
            {"event": "submission_end", "time_ns": 13_000_000, "thread": 2, "source_frame": 1, "value0": 1, "value1": 0, "value2": 0},
            {"event": "gpu_completion", "time_ns": 15_000_000, "thread": 3, "source_frame": 1, "value0": 1, "value1": 0, "value2": 0},
            {"event": "source_frame", "time_ns": 26_666_667, "thread": 1, "source_frame": 2, "value0": 0, "value1": 0, "value2": 0},
        ]
        log.write_text("\n".join("CRITICAL_PATH " + json.dumps(e) for e in evts) + "\n", encoding="utf-8")
        res = CRITICAL_PATH.summarize(CRITICAL_PATH.read_events(log))
        self.assertEqual(res["schema"], "lavender-shift.critical-path-summary.v1")
        self.assertEqual(res["source_frames"], 2)
        self.assertEqual(res["metrics_ns"]["submission_recording_median"], 1_000_000)
        self.assertEqual(res["metrics_ns"]["gpu_completion_median"], 2_000_000)
        self.assertTrue(res["gates"]["title_emitter"]["qualifies"])

    def test_summarize_low_spec_band_metrics(self) -> None:
        rows = [
            {
                "frame_time_us": "16600",
                "draw_calls": "5500",
                "present_count": "1",
                "present_deadline_misses": "0",
                "gpu_decoder_cpu_ns": "2000000",
                "gpu_recorder_cpu_ns": "3000000",
                "gpu_recorder_busy_ns": "3200000",
                "fh2_title_thread_cpu_time_ns": "4000000",
                "gpu_thread_reg_mem_wait_ns": "100000",
                "title_gpu_fence_wait_ns": "200000",
            }
            for _ in range(10)
        ]
        m = LOW_SPEC.band_metrics(rows, target_fps=60.0)
        assert m is not None
        self.assertTrue(m["gate_cadence"])
        self.assertEqual(m["title_thread_cpu_ms"], 4.0)

    def test_summarize_memory_ledger(self) -> None:
        ledger = self.tmp / "memory-capture1"
        ledger.mkdir()
        (ledger / "smaps.txt").write_text(
            "1000-2000 rw-s 00000000 00:01 1 /memfd:guest_arena\n"
            "Rss:              2048 kB\n"
            "Pss:              2048 kB\n"
            "Private_Dirty:       0 kB\n"
            "Swap:                0 kB\n"
            "SwapPss:             0 kB\n"
            "3000-4000 r-xp 00000000 00:01 2 /data/app/liblavender_shift.so\n"
            "Rss:              1024 kB\n"
            "Pss:              1024 kB\n"
            "Private_Dirty:       0 kB\n"
            "Swap:                0 kB\n"
            "SwapPss:             0 kB\n",
            encoding="utf-8",
        )
        (ledger / "kgsl-gpumem.txt").write_text(str(16 * 1024 * 1024), encoding="utf-8")
        res = MEM_LEDGER.summarize(ledger, top=5)
        self.assertEqual(res["classes_mb"]["guest arena"]["Pss"], 2.0)
        self.assertEqual(res["classes_mb"]["game code"]["Pss"], 1.0)
        self.assertEqual(res["kgsl_mb"]["gpumem"], 16.0)

    def test_thread_samples_and_subsystem_cpu(self) -> None:
        d = self.tmp / "samples"
        d.mkdir()
        (d / "threads.csv").write_text("thread,name\n10,Guest 823FDD80\n", encoding="utf-8")
        (d / "stacks.csv").write_text(
            'stack_id,stack\n'
            '0,"lavender_shift!sub_823FDD80;lavender_shift!sub_82F95788"\n'
            '1,"lavender_shift!sub_823FDD80;ntdll!NtWaitForSingleObject"\n',
            encoding="utf-8",
        )
        (d / "samples.csv").write_text(
            "t_ms,thread,cycles,stack_id\n"
            "100.0,10,5000000,0\n"
            "110.0,10,5000000,0\n"
            "120.0,10,100000,1\n",
            encoding="utf-8",
        )
        threads, stacks, samples = THREAD_SAMPLES.load(d)
        rep = THREAD_SAMPLES.summarize(
            threads, stacks, samples, 0.0, 1.0, 10, symbols={"sub_82F95788": "crowd.update_begin"}
        )
        t_rep = rep["threads"]["Guest 823FDD80"]
        self.assertEqual(t_rep["samples"], 3)
        self.assertAlmostEqual(t_rep["waiting_percent"], 33.33, places=1)
        self.assertTrue(any("crowd.update_begin" in e["name"] for e in t_rep["exclusive"]))

        groups = SUBSYSTEM_CPU.load_groups(ROOT / "config" / "performance" / "subsystems.toml")
        ns = argparse.Namespace(from_s=0.0, to_s=1.0, weight="wall", thread_prefix="Guest ", seconds=None)
        totals, _, sleepers = SUBSYSTEM_CPU.read_sampler(d, ns, groups)
        self.assertEqual(sleepers, [])
        self.assertIn("crowd", totals.group)

    def test_summarize_cpu_hotspots(self) -> None:
        markers = self.tmp / "markers.csv"
        markers.write_text("timestamp_ms,source_frame\n10.0,1\n26.0,2\n42.0,3\n", encoding="utf-8")
        samples = self.tmp / "samples.csv"
        samples.write_text(
            "timestamp_ms,cpu_ms,module,function,thread_id,guest_function,guest_address\n"
            "12.0,1.5,lavender_shift,sub_82F95788,10,sub_82F95788,82F95788\n"
            "30.0,2.5,lavender_shift,sub_82449A58,10,sub_82449A58,82449A58\n",
            encoding="utf-8",
        )
        rep = CPU_HOTSPOTS.summarize(markers, samples)
        self.assertEqual(rep["schema"], "lavender-shift.cpu-hotspots.v1")
        self.assertEqual(rep["source_frames"], 2)
        self.assertEqual(rep["top_guest_functions"][0]["name"], "sub_82449A58")
        self.assertIn("# CPU hotspot report", CPU_HOTSPOTS.markdown(rep))

    def test_map_generated_lines(self) -> None:
        gen_dir = self.tmp / "generated"
        gen_dir.mkdir()
        (gen_dir / "codegen.stamp").write_text(json.dumps({"fingerprint": "abc123"}), encoding="utf-8")
        (gen_dir / "lavender_shift_recomp.0.cpp").write_text(
            "DEFINE_REX_FUNC(sub_823FDD80)\n"
            "{\n"
            "\t// addi r3, r3, 1\n"
            "\tctx.r3.u64 += 1;\n"
            "loc_823FDD90:\n"
            "\t// blr\n"
            "\treturn;\n"
            "}\n",
            encoding="utf-8",
        )
        cap = self.tmp / "cap"
        cap.mkdir()
        (cap / "capture.json").write_text(json.dumps({"codegen_fingerprint": "abc123"}), encoding="utf-8")
        (cap / "samples.csv").write_text(
            "source_file,source_line\n"
            "generated/lavender_shift_recomp.0.cpp,4\n"
            "generated/lavender_shift_recomp.0.cpp,7\n",
            encoding="utf-8",
        )
        rc = MAP_LINES.main([str(cap), "--generated-dir", str(gen_dir)])
        self.assertEqual(rc, 0)
        text = (cap / "samples.csv").read_text(encoding="utf-8")
        self.assertIn("sub_823FDD80", text)
        self.assertIn("823FDD90", text)

    def test_measure_process_memory_parse_and_classify(self) -> None:
        log = self.tmp / "runtime.log"
        log.write_text(
            "Guest memory arena mapped: virtual base 0x200000000, physical base 0x300000000\n"
            "Function table initialized for module: code=82000000-83000000, image=82000000-83600000\n",
            encoding="utf-8",
        )
        guest = PROC_MEM.parse_log(log)
        self.assertEqual(guest["virtual_base"], 0x200000000)
        self.assertEqual(
            PROC_MEM.classify(0x283600000, 4096, PROC_MEM.MEM_MAPPED, guest, []),
            "guest dispatch table",
        )
        self.assertEqual(
            PROC_MEM.classify(0x2A0000000, 4096, PROC_MEM.MEM_MAPPED, guest, []),
            "guest physical A0 view",
        )

    def test_make_ab_route_and_clock_and_collect_and_experiment_and_settings_gate(self) -> None:
        # 1. make-ab-route
        base_route = (
            "lavender-shift-fh2-render-test-v1\n"
            "capture 500 start\n"
            "stop 1200\n"
        )
        ab_text = MAKE_AB.make(base_route, "gpu_buffer_replay", ("false", "true"), 300, 600, mark=True)
        self.assertIn("cvar 600 gpu_buffer_replay false", ab_text)
        self.assertIn("cvar 601 perf_aa_toggle 0", ab_text)
        self.assertIn("cvar 900 gpu_buffer_replay true", ab_text)
        self.assertIn("cvar 901 perf_aa_toggle 1", ab_text)

        # 2. check-fh2-render-test-clock
        events = [
            {"event": "fh2.render_test.configured", "session": "s1", "clock": "wall_time", "clock_hz": "30", "input_steps": "1", "captures": "1"},
            {"event": "fh2.render_test.input_step", "session": "s1", "index": "0", "skipped_steps": "0", "scheduled_frame": "1", "observed_frame": "1"},
            {"event": "fh2.render_test.capture", "session": "s1", "name": "c0", "frame": "1", "trigger_output_frame": "2", "trigger_elapsed_us": "35000", "capture_begin_elapsed_us": "35100", "capture_end_elapsed_us": "35200"},
        ]
        durations = [0, 20000, 20000, 20000]
        clk = CLOCK_CHECK.check_clock(events, durations)
        self.assertTrue(clk["passed"], clk)

        # 3. collect-recomp-session
        state = self.tmp / "state"
        (state / "logs").mkdir(parents=True)
        out = self.tmp / "out_session"
        (state / "logs" / "sess1.jsonl").write_text(
            "\n".join([
                json.dumps({"session": "sess1", "event": "fh2.render_test.configured", "output": str(out)}),
                json.dumps({"session": "sess1", "event": "fh2.render_test.complete"}),
            ]) + "\n",
            encoding="utf-8",
        )
        (state / "logs" / "sess1.perf.csv").write_text("frame_time_us\n16000\n", encoding="utf-8")
        COLLECT_SESSION.collect(state, "sess1", out)
        self.assertTrue((out / "events.jsonl").is_file())
        self.assertTrue((out / "perf.csv").is_file())

        # 4. check-recomp-experiment
        build = self.tmp / "build"
        gen = self.tmp / "gen"
        build.mkdir()
        gen.mkdir()
        shard = gen / "lavender_shift_recomp.0.cpp"
        shard.write_text("", encoding="utf-8")
        (build / "compile_commands.json").write_text(
            json.dumps([
                {"file": str(shard), "command": "clang-cl -msse4.1 -fasync-exceptions -flto=thin -c a.cpp"},
                {"file": str(self.tmp / "rt.cpp"), "command": "clang-cl CMakeFiles/rexruntime.dir/rt.cpp.obj"},
            ]),
            encoding="utf-8",
        )
        (build / "build.ninja").write_text("# frozen build\n", encoding="utf-8")
        self.assertEqual(CHECK_EXP.check(build, gen, ipo=True, pgo="off"), 1)

        # 5. check-fh2-settings-gate
        sg_state = self.tmp / "sg_state"
        (sg_state / "logs").mkdir(parents=True)
        sg_events = [{"event": "process.start", "utc": "2026-12-01T10:00:00Z"}]
        for _ in range(103):
            sg_events.append({"event": "hostui.open"})
            sg_events.append({"event": "hostui.closed"})
        for _ in range(3):
            sg_events.append({"event": "hostui.screen", "screen": "DISPLAY"})
        sg_events.append({"event": "hostui.layout", "screen": "DISPLAY", "inside": "1"})
        sg_events.append({"event": "fh2.render_test.capture", "name": "paused", "vehicle_x": "0", "vehicle_y": "0", "vehicle_z": "0"})
        sg_events.append({"event": "fh2.render_test.capture", "name": "driving", "vehicle_x": "30", "vehicle_y": "0", "vehicle_z": "0"})
        (sg_state / "logs" / "s.jsonl").write_text(
            "\n".join(json.dumps(e) for e in sg_events) + "\n", encoding="utf-8"
        )
        self.assertEqual(SETTINGS_GATE.check(sg_state), [])

    def test_frame_replay_regression_and_benchmark_timings(self) -> None:
        dump = self.tmp / "scene.fh2frame"
        dump.write_bytes(b"DUMP")
        work_root = self.tmp / "work"
        payload = struct.pack("<4I", 1, 2, 3, 4)

        class FakeFrameReplay:
            @staticmethod
            def replay(d, out, label, shader_dirs, cvars, build_dir, timeout, root):
                w = out / label
                w.mkdir(parents=True, exist_ok=True)
                (w / f"{d.name}.replay.bin").write_bytes(payload)
                return {"executed": True, "readback": True}

        r_write = TEST_REPLAYS.run_one(
            FakeFrameReplay, dump, work_root, [], [], self.tmp, 60, self.tmp, write_golden=True
        )
        self.assertEqual(r_write["golden_differing_words"], 0)
        r_pass = TEST_REPLAYS.run_one(
            FakeFrameReplay, dump, work_root, [], [], self.tmp, 60, self.tmp, write_golden=False
        )
        self.assertNotIn("failure", r_pass)
        self.assertEqual(r_pass["golden_differing_words"], 0)

        # Negative control: corrupt golden -> must fail!
        Path(f"{dump}.native.golden.bin").write_bytes(struct.pack("<4I", 1, 2, 99, 4))
        r_fail = TEST_REPLAYS.run_one(
            FakeFrameReplay, dump, work_root, [], [], self.tmp, 60, self.tmp, write_golden=False
        )
        self.assertIn("failure", r_fail)
        self.assertEqual(r_fail["golden_differing_words"], 1)

        # benchmark-fh2-renderings timings helper
        perf_csv = self.tmp / "bench.perf.csv"
        rows = ["frame_time_us,guest_frame_gpu_timing_samples,native_gpu_timing_drops,guest_frame_gpu_time_ns,gpu_decoded_draws"]
        for i in range(10):
            rows.append(f"16000,1,0,{2_000_000 + i * 100_000},3000")
        perf_csv.write_text("\n".join(rows) + "\n", encoding="utf-8")
        t = BENCH_RENDERINGS.timings(perf_csv, warmup=2, minimum=5, metric="gpu")
        self.assertEqual(t["samples"], 8)
        self.assertAlmostEqual(t["gpu_median_ms"], 2.55, places=2)

    def test_lavender_crash_bundle_and_redaction(self) -> None:
        state = self.tmp / "crash_state"
        (state / "logs").mkdir(parents=True)
        (state / "crashes").mkdir(parents=True)
        (state / "config").mkdir(parents=True)
        exe = self.tmp / "lavender_shift.exe"
        exe.write_bytes(b"MZ-fake-exe")
        started = datetime.now(timezone.utc)
        user = os.environ.get("USERNAME") or os.environ.get("USER") or "testuser"

        (state / "logs" / "sess-01.jsonl").write_text(
            "\n".join([
                json.dumps({"event": "process.start", "pid": 4242, "session": "sess-01", "utc": CRASH.iso_utc(started)}),
                json.dumps({"event": "logging.ready", "pid": 4242, "session": "sess-01", "renderer": "vulkan"}),
                json.dumps({"event": "graphics.device.selected", "pid": 4242, "session": "sess-01", "backend": "vulkan", "name": "TestGPU", "driver_version": "1.2.3"}),
            ]) + "\n",
            encoding="utf-8",
        )
        (state / "crashes" / "sess-01-unhandled.txt").write_text(
            f"code=0xC0000005 address=0x1000 operation=read\n"
            f"fault_module=nvoglv64.dll fault_offset=0x1234\n"
            f"#0 0x1000 nvoglv64!crash\n"
            f"local_path=C:\\Users\\{user}\\secret\\file.txt\n",
            encoding="utf-8",
        )
        (state / "config" / "lavender_shift.toml").write_text(
            'gpu_backend = "vulkan"\n'
            'lavender_native_renderer = "native"\n'
            'secret_user_note = "should_not_appear"\n',
            encoding="utf-8",
        )

        rec = CRASH.create(state, exe, started, 4242, -1073741819, collect_system=False)
        self.assertTrue(rec["crash_id"].startswith("lscrash-v1-"))
        self.assertEqual(rec["graphics_driver"], "NVIDIA")
        bundle = Path(rec["bundle"])
        self.assertTrue(bundle.is_file())
        with zipfile.ZipFile(bundle, "r") as zf:
            names = set(zf.namelist())
            self.assertIn("report.json", names)
            self.assertIn("crash.txt", names)
            report = json.loads(zf.read("report.json").decode("utf-8"))
            self.assertEqual(report["schema"], "lavender-shift.crash-report.v1")
            self.assertIn("gpu_backend", report["settings"])
            self.assertNotIn("secret_user_note", report["settings"])
            crash_txt = zf.read("crash.txt").decode("utf-8")
            self.assertNotIn(f"\\{user}\\", crash_txt)
        pend = CRASH.pending(state)
        self.assertTrue(pend["pending"])


if __name__ == "__main__":
    unittest.main()
