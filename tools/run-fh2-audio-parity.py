#!/usr/bin/env python3
"""Paired Live Audio Parity Harness for Lavender Shift (Xbox 360 FH2 TU2).

Captures synchronized 48 kHz 16-bit stereo PCM WAVs + per-frame stem telemetry JSONL from:
  1. Xenos Guest FMOD Oracle (`--lavender_native_audio=false`)
  2. Shift Engine Native Audio (`--lavender_native_audio=true`)
on identical deterministic `.fh2test` scripts and isolated copies of a read-only render seed.

Converts stem telemetry JSONL into shift-engine's exact `diff-audio.py` v2 schema
(`rpm_series`, `music_track_index_series`, `stems_dbfs`) and invokes:
  `shift-engine/tools/parity/diff-audio.py --game fh2 --oracle-wav ... --native-wav ...
   --oracle-telemetry ... --native-telemetry ... --require-telemetry --out-json ...`

Supports offline mode (`--offline-oracle-dir` + `--offline-native-dir`) and `--self-test`.
Exits 0 ONLY when ALL audio parity gates PASS (zero silent passes).
"""
from __future__ import annotations

import argparse
import json
import math
import subprocess
import sys
import tempfile
import wave
from pathlib import Path
from typing import Any

import numpy as np

DEFAULT_AUDIO_SCENARIO = "config/render-tests/parity/suite_07_audio_parity.fh2test"

SHIFT_DIFF_AUDIO = (
    Path(__file__).resolve().parents[2]
    / "shift-engine"
    / "tools"
    / "parity"
    / "diff-audio.py"
)


def _linear_to_dbfs(val: float) -> float:
    v = max(0.0, float(val))
    if v <= 1e-5:
        return -96.0
    return round(20.0 * math.log10(v), 2)


def _wav_duration_seconds(wav_path: Path | None) -> float | None:
    if wav_path is None or not wav_path.is_file():
        return None
    try:
        with wave.open(str(wav_path), "rb") as wf:
            fr = wf.getframerate()
            return (wf.getnframes() / float(fr)) if fr > 0 else None
    except Exception:
        return None


def build_diff_audio_telemetry(
    stem_jsonl_path: Path,
    out_telemetry_path: Path,
    wav_path: Path | None = None,
) -> dict[str, Any]:
    """Convert lavender-shift per-frame audio stem JSONL to diff-audio.py v2 telemetry JSON."""
    rows: list[dict[str, Any]] = []
    if stem_jsonl_path.is_file():
        for line in stem_jsonl_path.read_text(encoding="utf-8", errors="ignore").splitlines():
            line = line.strip()
            if not line:
                continue
            try:
                rows.append(json.loads(line))
            except Exception:
                continue

    active_events: list[str] = []
    stem_peaks: dict[str, float] = {
        "engine": 0.0,
        "other_cars": 0.0,
        "tyres": 0.0,
        "wind": 0.0,
        "ambience": 0.0,
        "music": 0.0,
        "vo": 0.0,
        "reverb_wet": 0.0,
    }
    first_armed_idx: int | None = None
    armed_frames = 0
    fmod_native_frames = 0
    native_active_frames = 0
    first_native_ready_frame: int | None = None
    armed_rows: list[dict[str, Any]] = []

    for idx, r in enumerate(rows):
        if bool(r.get("audio_capture_armed", False)):
            armed_frames += 1
            if first_armed_idx is None:
                first_armed_idx = idx
            armed_rows.append(r)
        if r.get("fmod_mode") == "native":
            fmod_native_frames += 1
        if bool(r.get("native_active", False)):
            native_active_frames += 1
            if first_native_ready_frame is None:
                first_native_ready_frame = int(r.get("frame", idx + 1) or (idx + 1))

        out_rms = float(r.get("output_rms", 0.0) or 0.0)
        gains = r.get("bus_gains") or []

        def g_at(ci: int) -> float:
            return float(gains[ci]) if ci < len(gains) else 1.0

        # Estimate active stem energy from live output RMS modulated by verified TU2 22-category gains
        # and active physical state (engine, other cars, tyres, wind, ambience, music, vo, reverb).
        if bool(r.get("valid_driving", False)):
            stem_peaks["engine"] = max(stem_peaks["engine"], out_rms * g_at(0))
            if int(r.get("other_car_count", 0) or 0) > 0:
                stem_peaks["other_cars"] = max(stem_peaks["other_cars"], out_rms * g_at(3))
            if float(r.get("max_wheel_slip", 0.0) or 0.0) > 0.05 or float(r.get("speed_mps", 0.0) or 0.0) > 2.0:
                stem_peaks["tyres"] = max(stem_peaks["tyres"], out_rms * g_at(4))
            if float(r.get("speed_mps", 0.0) or 0.0) > 5.0:
                stem_peaks["wind"] = max(stem_peaks["wind"], out_rms * g_at(5))
            stem_peaks["ambience"] = max(stem_peaks["ambience"], out_rms * g_at(6))
            if not bool(r.get("radio_off", True)):
                stem_peaks["music"] = max(stem_peaks["music"], out_rms * g_at(8))
            if int(r.get("in_tunnel", 0) or 0) > 0:
                stem_peaks["reverb_wet"] = max(stem_peaks["reverb_wet"], out_rms * 0.5)
        evs = r.get("active_fev_events") or []
        for ev in evs:
            active_events.append(str(ev))
            if str(ev).startswith("vo:") or str(ev).startswith("ui:"):
                stem_peaks["vo"] = max(stem_peaks["vo"], out_rms * g_at(18))

    # Align rpm_series, track_series, and skip_time_s strictly to armed WAV capture rows so
    # pre-capture warmup rows never time-shift telemetry relative to the recorded WAV.
    series_rows = armed_rows if armed_rows else rows
    prev_station: int | None = None
    if armed_rows and first_armed_idx:
        for r in rows[:first_armed_idx]:
            st0 = int(r.get("radio_station", -1) if r.get("radio_station") is not None else -1)
            if st0 >= 0:
                prev_station = st0

    raw_rpm: list[float] = []
    raw_track: list[int] = []
    raw_elapsed: list[float] = []
    have_elapsed = bool(series_rows)
    skip_pos: int | None = None
    skip_elapsed_s: float | None = None

    for pos, r in enumerate(series_rows):
        gains = r.get("bus_gains") or []
        focus_gain = float(gains[0]) if len(gains) > 0 else 1.0
        engine_audible = bool(r.get("valid_driving", False)) and focus_gain > 0.01
        rpm = float(r.get("rpm", 0.0) or 0.0) if engine_audible else 0.0
        raw_rpm.append(round(rpm, 2))
        st = int(r.get("radio_station", -1) if r.get("radio_station") is not None else -1)
        raw_track.append(st)
        el = r.get("armed_elapsed_s")
        el_f = float(el) if el is not None else -1.0
        if el_f < 0.0:
            have_elapsed = False
        raw_elapsed.append(el_f)
        if prev_station is not None and st >= 0 and prev_station >= 0 and st != prev_station and skip_pos is None:
            skip_pos = pos
            if el_f >= 0.0:
                skip_elapsed_s = el_f
        if st >= 0:
            prev_station = st

    wav_dur_s = _wav_duration_seconds(wav_path)
    if have_elapsed and len(series_rows) >= 2 and raw_elapsed[-1] > 0.05:
        t_src = np.asarray(raw_elapsed, dtype=np.float64)
        total_t = wav_dur_s if (wav_dur_s is not None and wav_dur_s > 0.1) else float(t_src[-1])
        t_uni = np.linspace(0.0, total_t, len(series_rows), dtype=np.float64)
        rpm_interp = np.interp(t_uni, t_src, np.asarray(raw_rpm, dtype=np.float64))
        idx_nn = np.clip(np.searchsorted(t_src, t_uni, side="left"), 0, len(raw_track) - 1)
        rpm_series = [round(float(v), 2) for v in rpm_interp]
        track_series = [int(raw_track[int(i)]) for i in idx_nn]
    else:
        rpm_series = raw_rpm
        track_series = raw_track

    skip_time_s: float | None = None
    if skip_pos is not None:
        if skip_elapsed_s is not None:
            skip_time_s = round(skip_elapsed_s, 3)
        elif wav_dur_s is not None and wav_dur_s > 0.0 and len(series_rows) > 0:
            skip_time_s = round(wav_dur_s * (skip_pos / float(len(series_rows))), 3)
        else:
            skip_time_s = round(skip_pos / 60.0, 3)

    stems_dbfs = {k: _linear_to_dbfs(v) for k, v in stem_peaks.items()}
    payload: dict[str, Any] = {
        "schema": "lavender-shift.audio-stem-telemetry.v2",
        "game": "fh2",
        "frame_count": len(rows),
        "armed_frames": armed_frames,
        "first_armed_row": first_armed_idx,
        "fmod_native_frames": fmod_native_frames,
        "native_active_frames": native_active_frames,
        "first_native_ready_frame": first_native_ready_frame,
        "rpm_series": rpm_series,
        "music_track_index_series": track_series,
        "skip_time_s": skip_time_s,
        "stems_dbfs": stems_dbfs,
        "active_fev_events": sorted(set(active_events)),
        "frames": rows,
    }
    out_telemetry_path.parent.mkdir(parents=True, exist_ok=True)
    out_telemetry_path.write_text(json.dumps(payload, indent=2), encoding="utf-8")
    return payload


def build_capture_command(
    repo_root: Path,
    scenario: Path,
    state_root: Path,
    build_dir: Path,
    run_out_dir: Path,
    wav_path: Path,
    stem_log_path: Path,
    *,
    native_audio: bool,
    timeout: int,
    extra_args: list[str],
) -> list[str]:
    cmd = [
        sys.executable,
        str(repo_root / "tools" / "run-fh2-render-test.py"),
        str(scenario),
        "--build-directory",
        str(build_dir),
        "--state-root",
        str(state_root),
        "--output",
        str(run_out_dir),
        "--timeout",
        str(timeout),
        f"--game-argument=--lavender_native_audio={'true' if native_audio else 'false'}",
        "--game-argument=--lavender_native_audio_output=true",
        f"--game-argument=--lavender_audio_dump_wav={wav_path}",
        f"--game-argument=--lavender_audio_stem_log={stem_log_path}",
    ]
    if not native_audio:
        # Force retail Xbox 360 5.1 FMOD output on the guest oracle so 2-ch host auto-stereo
        # never drops Center/Surround engine pan channels from _CMT.xml (-4.8 dB regression).
        cmd += [
            "--game-argument=--lavender_fmod_stereo=false",
            "--game-argument=--lavender_fmod_stereo_auto=false",
        ]
    for a in extra_args:
        cmd.append(f"--game-argument={a}")
    return cmd


def run_diff_audio_v2(
    oracle_wav: Path,
    native_wav: Path,
    oracle_telemetry: Path | None,
    native_telemetry: Path | None,
    out_json: Path,
    *,
    scenario_name: str,
    skip_time_s: float | None = None,
    require_telemetry: bool = True,
) -> tuple[int, dict[str, Any]]:
    if not SHIFT_DIFF_AUDIO.is_file():
        raise SystemExit(f"Missing shared shift-engine diff-audio.py at {SHIFT_DIFF_AUDIO}")
    cmd = [
        sys.executable,
        str(SHIFT_DIFF_AUDIO),
        "--game",
        "fh2",
        "--oracle-wav",
        str(oracle_wav),
        "--native-wav",
        str(native_wav),
        "--scenario",
        scenario_name,
        "--out-json",
        str(out_json),
    ]
    if oracle_telemetry is not None:
        cmd += ["--oracle-telemetry", str(oracle_telemetry)]
    if native_telemetry is not None:
        cmd += ["--native-telemetry", str(native_telemetry)]
    if skip_time_s is not None:
        cmd += ["--skip-time-s", str(skip_time_s)]
    if require_telemetry:
        cmd.append("--require-telemetry")
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.stdout:
        print(res.stdout.rstrip())
    if res.stderr:
        print(res.stderr.rstrip(), file=sys.stderr)
    data = json.loads(out_json.read_text(encoding="utf-8")) if out_json.is_file() else {"passed": False}
    return int(res.returncode), data


def run_self_test() -> int:
    """Offline self-test verifying stem telemetry conversion + diff-audio.py v2 GREEN & RED controls."""
    import importlib.util

    if not SHIFT_DIFF_AUDIO.is_file():
        raise SystemExit(f"Missing shared diff-audio.py: {SHIFT_DIFF_AUDIO}")
    spec = importlib.util.spec_from_file_location("_shift_diff_audio", SHIFT_DIFF_AUDIO)
    assert spec and spec.loader
    mod = importlib.util.module_from_spec(spec)
    sys.modules["_shift_diff_audio"] = mod
    spec.loader.exec_module(mod)

    with tempfile.TemporaryDirectory(prefix="fh2_audio_parity_test_") as td:
        tmp = Path(td)
        sr = 48000
        dur = 2.0
        t = np.arange(int(sr * dur), dtype=np.float64) / sr
        env = np.where(t >= 0.10, 0.75 + 0.25 * np.sin(2 * math.pi * 1.5 * t), 0.0)
        # Engine-like harmonic sweep tracking rising RPM (900 -> 6900 RPM) + distinct post-skip music bed at t=1.0s
        f_eng = 75.0 + 225.0 * (t / dur)
        phase = 2.0 * math.pi * np.cumsum(f_eng) / sr
        music_pre = np.where(t < 1.0, 0.08 * np.sin(2 * math.pi * 440 * t), 0.0)
        music_post = np.where(t >= 1.0, 0.14 * np.sin(2 * math.pi * 1800 * t), 0.0)
        sig_l = env * (0.28 * np.sin(phase) + 0.14 * np.sin(2.0 * phase) + music_pre + music_post)
        sig_r = env * (0.26 * np.sin(phase) + 0.13 * np.sin(2.0 * phase) + 0.9 * (music_pre + music_post))
        stereo = np.stack([sig_l, sig_r], axis=1)

        o_wav = tmp / "oracle.wav"
        n_wav = tmp / "native.wav"
        mod.write_wav_multichannel(o_wav, sr, stereo, bit_depth=16)
        mod.write_wav_multichannel(n_wav, sr, stereo, bit_depth=16)

        # Write realistic per-frame stem telemetry JSONL (rows 0..29 unarmed, 30..119 armed,
        # station switch at armed row 45 -> elapsed 1.0s at 45 Hz variable FPS!).
        o_jsonl = tmp / "oracle_stems.jsonl"
        n_jsonl = tmp / "native_stems.jsonl"
        lines = []
        for i in range(120):
            armed = i >= 30
            el = ((i - 30) / 45.0) if armed else -1.0
            rpm = 900.0 + ((i - 30) / 89.0) * 6000.0 if armed else 900.0
            st = 0 if i < 75 else 1
            row = {
                "frame": i + 1,
                "valid_driving": True,
                "audio_capture_armed": armed,
                "armed_elapsed_s": round(el, 4),
                "fmod_mode": "native" if i >= 10 else "guest",
                "native_active": i >= 10,
                "rpm": rpm,
                "speed_mps": 5.0 + i * 0.4,
                "other_car_count": 2,
                "max_wheel_slip": 0.2,
                "in_tunnel": 1 if 80 <= i <= 100 else 0,
                "radio_station": st,
                "radio_off": False,
                "output_rms": 0.25,
                "bus_gains": [1.0] * 22,
                "active_fev_events": ["vo:intro"] if i == 10 else [],
            }
            lines.append(json.dumps(row))
        o_jsonl.write_text("\n".join(lines) + "\n", encoding="utf-8")
        n_jsonl.write_text("\n".join(lines) + "\n", encoding="utf-8")

        o_tel = tmp / "oracle.telemetry.json"
        n_tel = tmp / "native.telemetry.json"
        tel = build_diff_audio_telemetry(o_jsonl, o_tel, wav_path=o_wav)
        build_diff_audio_telemetry(n_jsonl, n_tel, wav_path=n_wav)
        assert tel["frame_count"] == 120 and abs(tel["skip_time_s"] - 1.0) < 0.01, tel
        assert tel["armed_frames"] == 90 and tel["first_armed_row"] == 30, tel
        assert len(tel["rpm_series"]) == 90 and len(tel["music_track_index_series"]) == 90, tel
        assert tel["fmod_native_frames"] == 110 and tel["first_native_ready_frame"] == 11, tel
        assert all(v > -45.0 for v in tel["stems_dbfs"].values()), tel["stems_dbfs"]

        # 1. Clean GREEN pair -> rc == 0 & passed == True
        rc_ok, rep_ok = run_diff_audio_v2(
            o_wav, n_wav, o_tel, n_tel, tmp / "green.json",
            scenario_name="fh2_self_test_green", skip_time_s=tel["skip_time_s"], require_telemetry=True,
        )
        assert rc_ok == 0 and rep_ok.get("passed") is True, (rc_ok, rep_ok)

        # 2. Negative control: silent native candidate -> rc != 0 & passed == False!
        bad_wav = tmp / "native_silent.wav"
        mod.write_wav_multichannel(bad_wav, sr, np.zeros_like(stereo), bit_depth=16)
        rc_bad, rep_bad = run_diff_audio_v2(
            o_wav, bad_wav, o_tel, n_tel, tmp / "red_silent.json",
            scenario_name="fh2_self_test_red", skip_time_s=tel["skip_time_s"], require_telemetry=True,
        )
        assert rc_bad != 0 and rep_bad.get("passed") is False, (rc_bad, rep_bad)

    print("[fh2-audio-parity] self-test PASSED (GREEN pair passed, silent negative control failed loudly)")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description="FH2 TU2 Paired Live Audio Parity Harness (Xenos FMOD vs Native).")
    ap.add_argument("--self-test", action="store_true", help="Run offline self-test without launching GPU")
    ap.add_argument("--scenario", type=Path, default=Path(DEFAULT_AUDIO_SCENARIO))
    ap.add_argument("--state-root", type=Path, help="Read-only pinned FH2 render seed")
    ap.add_argument("--build-directory", type=Path, default=Path("out/build/win-amd64-release"))
    ap.add_argument("--out-dir", type=Path, help="Output directory for WAVs, telemetry, and report")
    ap.add_argument("--offline-oracle-dir", type=Path, help="Existing oracle dir with fh2_audio_parity.wav + stem_telemetry.jsonl")
    ap.add_argument("--offline-native-dir", type=Path, help="Existing native dir with fh2_audio_parity.wav + stem_telemetry.jsonl")
    ap.add_argument("--extra-arg", action="append", default=[])
    ap.add_argument("--timeout", type=int, default=240)
    args = ap.parse_args()

    if args.self_test:
        return run_self_test()
    if not args.out_dir:
        ap.error("--out-dir is required unless --self-test is set")

    repo_root = Path(__file__).resolve().parent.parent
    args.out_dir = args.out_dir.resolve()
    args.out_dir.mkdir(parents=True, exist_ok=True)

    if args.offline_oracle_dir and args.offline_native_dir:
        oracle_dir = args.offline_oracle_dir
        native_dir = args.offline_native_dir
    else:
        if not args.state_root:
            ap.error("--state-root is required for live capture mode")
        scenario = args.scenario if args.scenario.is_absolute() else (repo_root / args.scenario)
        oracle_dir = args.out_dir / "oracle"
        native_dir = args.out_dir / "native"
        oracle_dir.mkdir(parents=True, exist_ok=True)
        native_dir.mkdir(parents=True, exist_ok=True)

        cmd_o = build_capture_command(
            repo_root,
            scenario,
            args.state_root,
            args.build_directory,
            oracle_dir / "run",
            oracle_dir / "fh2_audio_parity.wav",
            oracle_dir / "stem_telemetry.jsonl",
            native_audio=False,
            timeout=args.timeout,
            extra_args=args.extra_arg,
        )
        cmd_n = build_capture_command(
            repo_root,
            scenario,
            args.state_root,
            args.build_directory,
            native_dir / "run",
            native_dir / "fh2_audio_parity.wav",
            native_dir / "stem_telemetry.jsonl",
            native_audio=True,
            timeout=args.timeout,
            extra_args=args.extra_arg,
        )
        print("[fh2-audio-parity] Capturing Xenos guest FMOD oracle...")
        if subprocess.run(cmd_o, cwd=str(repo_root)).returncode != 0:
            raise SystemExit("Oracle Xenos FMOD audio capture failed")
        print("[fh2-audio-parity] Capturing Shift Engine Native audio...")
        if subprocess.run(cmd_n, cwd=str(repo_root)).returncode != 0:
            raise SystemExit("Native audio capture failed")

    o_wav = oracle_dir / "fh2_audio_parity.wav"
    n_wav = native_dir / "fh2_audio_parity.wav"
    if not o_wav.is_file() or not n_wav.is_file():
        raise SystemExit(f"Missing captured WAV(s): oracle={o_wav.exists()} native={n_wav.exists()}")

    o_tel_path = args.out_dir / "oracle.telemetry.json"
    n_tel_path = args.out_dir / "native.telemetry.json"
    o_tel = build_diff_audio_telemetry(oracle_dir / "stem_telemetry.jsonl", o_tel_path, wav_path=o_wav)
    n_tel = build_diff_audio_telemetry(native_dir / "stem_telemetry.jsonl", n_tel_path, wav_path=n_wav)

    diff_json = args.out_dir / "diff_audio_v2.json"
    rc, diff_rep = run_diff_audio_v2(
        o_wav,
        n_wav,
        o_tel_path,
        n_tel_path,
        diff_json,
        scenario_name=args.scenario.stem,
        skip_time_s=o_tel.get("skip_time_s"),
        require_telemetry=True,
    )
    overall = {
        "schema": "lavender-shift.fh2-audio-parity-report.v2",
        "game": "fh2",
        "passed": bool(rc == 0 and diff_rep.get("passed", False)),
        "diff_audio_returncode": rc,
        "oracle_wav": str(o_wav),
        "native_wav": str(n_wav),
        "oracle_telemetry": str(o_tel_path),
        "native_telemetry": str(n_tel_path),
        "oracle_stems_dbfs": o_tel.get("stems_dbfs"),
        "native_stems_dbfs": n_tel.get("stems_dbfs"),
        "oracle_armed_frames": o_tel.get("armed_frames", 0),
        "native_armed_frames": n_tel.get("armed_frames", 0),
        "native_fmod_native_frames": n_tel.get("fmod_native_frames", 0),
        "native_active_frames": n_tel.get("native_active_frames", 0),
        "native_first_ready_frame": n_tel.get("first_native_ready_frame"),
        "native_fmod_mode_verified": bool(n_tel.get("fmod_native_frames", 0) > 0),
        "diff_audio": diff_rep,
    }
    report_path = args.out_dir / "audio_parity_report.json"
    report_path.write_text(json.dumps(overall, indent=2), encoding="utf-8")
    print(f"[fh2-audio-parity] Wrote {report_path} (passed={overall['passed']})")
    return 0 if overall["passed"] else 2


if __name__ == "__main__":
    raise SystemExit(main())
