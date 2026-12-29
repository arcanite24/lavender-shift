"""Unit tests for tools/summarize-performance.py."""

from __future__ import annotations

import importlib.util
import json
import tempfile
import unittest
from pathlib import Path

TOOLS_DIR = Path(__file__).resolve().parents[1]


def _load(filename: str, name: str):
    spec = importlib.util.spec_from_file_location(name, TOOLS_DIR / filename)
    module = importlib.util.module_from_spec(spec)
    assert spec.loader is not None
    spec.loader.exec_module(module)
    return module


PERF = _load("summarize-performance.py", "summarize_performance")


class SummarizePerformanceTests(unittest.TestCase):
    def setUp(self) -> None:
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.tmp = Path(tmp.name)

    def _write_csv(self, name: str, header: list[str], rows: list[list[object]]) -> Path:
        path = self.tmp / name
        lines = [",".join(header)] + [",".join(str(v) for v in row) for row in rows]
        path.write_text("\n".join(lines) + "\n", encoding="utf-8")
        return path

    def test_basic_summary_skips_init_row_and_handles_truncated_tail(self) -> None:
        header = [
            "frame_time_us",
            "fps",
            "draw_calls",
            "command_buffer_stalls",
            "texture_cache_hits",
            "texture_cache_misses",
            "pipeline_cache_hits",
            "pipeline_cache_misses",
        ]
        csv_path = self.tmp / "basic.perf.csv"
        csv_path.write_text(
            ",".join(header)
            + "\n"
            + "0,0,0,0,0,0,0,0\n"
            + "16000,62.5,2500,1,900,100,450,50\n"
            + "17000,58.8,2600,2,950,50,480,20\n"
            + "18000,55.5,2700,0,980,20,490,10\n"
            + "19000,52.6,2800\n",  # truncated trailing row
            encoding="utf-8",
        )
        res = PERF.summarize(csv_path)
        self.assertEqual(res["schema"], "lavender-shift.performance-summary.v1")
        self.assertEqual(res["frames"]["sample_count"], 3)
        self.assertEqual(res["frames"]["frame_time_us"]["median"], 17000.0)
        self.assertEqual(res["frames"]["counter_totals"]["draw_calls"], 7800)
        self.assertAlmostEqual(res["frames"]["cache_hit_rate_percent"]["texture"], 94.333333, places=4)
        self.assertAlmostEqual(res["frames"]["cache_hit_rate_percent"]["pipeline"], 94.666667, places=4)

    def test_optional_counter_groups_and_markdown_and_baseline_comparison(self) -> None:
        header = [
            "frame_time_us",
            "fps",
            "draw_calls",
            "command_buffer_stalls",
            "texture_cache_hits",
            "texture_cache_misses",
            "pipeline_cache_hits",
            "pipeline_cache_misses",
            "guest_vblank_count",
            "guest_vblank_delta_ns",
            "simulation_tick_count",
            "source_frame_count",
            "present_count",
            "present_delta_ns",
            "present_queue_depth",
            "present_deadline_misses",
            "duplicate_present_count",
            "dropped_present_count",
            "simulation_time_ns",
            "simulation_delta_invalid",
            "guest_frame_gpu_time_ns",
            "native_composition_gpu_time_ns",
            "native_selection_gpu_time_ns",
            "guest_frame_gpu_timing_samples",
            "native_composition_gpu_timing_samples",
            "native_selection_gpu_timing_samples",
            "native_gpu_timing_drops",
        ]
        rows = [
            [16667, 60.0, 3000, 0, 100, 0, 50, 0, 1, 16667000, 1, 1, 1, 16667000, 1, 0, 0, 0, 16667000, 0, 2000000, 1500000, 500000, 1, 1, 1, 0],
            [16667, 60.0, 3100, 0, 100, 0, 50, 0, 1, 16667000, 1, 1, 1, 16667000, 1, 0, 0, 0, 16667000, 0, 3000000, 2500000, 700000, 1, 1, 1, 0],
        ]
        base_csv = self._write_csv("base.perf.csv", header, rows)
        cand_rows = [
            [15000, 66.6, 3000, 0, 100, 0, 50, 0, 1, 15000000, 1, 1, 1, 15000000, 1, 0, 0, 0, 15000000, 0, 1800000, 1400000, 400000, 1, 1, 1, 0],
            [15000, 66.6, 3100, 0, 100, 0, 50, 0, 1, 15000000, 1, 1, 1, 15000000, 1, 0, 0, 0, 15000000, 0, 2200000, 1600000, 600000, 1, 1, 1, 0],
        ]
        cand_csv = self._write_csv("cand.perf.csv", header, cand_rows)

        base_summary = PERF.summarize(base_csv)
        cand_summary = PERF.summarize(cand_csv)
        PERF.add_comparison(cand_summary, base_summary)

        self.assertIn("presentation", cand_summary)
        self.assertAlmostEqual(cand_summary["presentation"]["simulation_time"]["wall_time_ratio"], 1.0, places=4)
        self.assertEqual(cand_summary["native_renderer_gpu_timing"]["mean_microseconds"]["guest_frame"], 2000.0)
        self.assertLess(cand_summary["comparison"]["metrics"]["median_frame_time_us"]["delta_percent"], 0.0)

        md = PERF.markdown(cand_summary)
        self.assertIn("## Baseline comparison", md)
        self.assertIn("FH2 source-frame cadence", md)
        self.assertIn("## Native renderer GPU timing", md)

    def test_incomplete_optional_set_raises(self) -> None:
        header = [
            "frame_time_us",
            "fps",
            "draw_calls",
            "command_buffer_stalls",
            "texture_cache_hits",
            "texture_cache_misses",
            "pipeline_cache_hits",
            "pipeline_cache_misses",
            "xma_no_space_stalls",
        ]
        csv_path = self._write_csv("bad.perf.csv", header, [[16000, 60, 100, 0, 1, 0, 1, 0, 0], [16000, 60, 100, 0, 1, 0, 1, 0, 0]])
        with self.assertRaises(PERF.CaptureError):
            PERF.summarize(csv_path)

    def test_cli_writes_output_file(self) -> None:
        header = [
            "frame_time_us",
            "fps",
            "draw_calls",
            "command_buffer_stalls",
            "texture_cache_hits",
            "texture_cache_misses",
            "pipeline_cache_hits",
            "pipeline_cache_misses",
        ]
        csv_path = self._write_csv("cli.perf.csv", header, [[16000, 62.5, 100, 0, 10, 0, 5, 0], [17000, 58.8, 120, 0, 10, 0, 5, 0]])
        out_json = self.tmp / "out" / "summary.json"
        rc = PERF.main([str(csv_path), "--output", str(out_json)])
        self.assertEqual(rc, 0)
        parsed = json.loads(out_json.read_text(encoding="utf-8"))
        self.assertEqual(parsed["schema"], "lavender-shift.performance-summary.v1")


if __name__ == "__main__":
    unittest.main()
