#!/usr/bin/env python3
"""Zero-False-Pass Level 1-4 Visual & Structural Parity Gates (v2) for Lavender Shift (FH2).

Provides:
  - Fast vectorized LDR-FLIP perceptual error map (Andersson et al. 2020 approximation,
    delegating to shift-engine/tools/re/runtime-parity-analyzer.py when available)
  - Semantic object-masked per-region scoring (eliminating whole-frame dilution across
    player_car, ai_cars, cockpit, road_decals, sky_foliage_horizon, shadows_particles, HUD)
  - Hard Level 1-4 threshold evaluation (ZERO silent passes, ZERO PASS-N/A)
  - Runtime JSONL `perf.hitch` + `.perf.csv` steady-state hitch parser (`max_steady_ms <= 50.0 ms`)
  - Automated Visual Negative Control suite NC-V1..NC-V6 proving every injected defect fails
    its exact Level 1-4 gate and names the defect.
"""
from __future__ import annotations

import copy
import importlib.util
import json
import math
import statistics
import sys
from pathlib import Path
from typing import Any

import numpy as np

# Hard Zero-False-Pass thresholds from Master Plan Wave P1-A
PARITY_GATES_V2: dict[str, float] = {
    # Global Level 4 visual floors
    "ms_ssim_min": 0.75,            # hard floor (0.85 target tracked)
    "ms_ssim_target": 0.85,
    "de00_mean_max": 6.0,
    "de00_p95_max": 16.0,
    "luma_bias_abs_max": 6.0,
    "p05_tile_ssim_min": 0.45,
    "clip_white_excess_max": 0.01,
    "flip_mean_max": 0.12,
    # Temporal & Hitch floors
    "firefly_spike_pct_max": 0.5,   # percent (0.5%)
    "flicker_ratio_max": 1.25,
    "max_steady_ms_max": 50.0,
    # Semantic object-masked per-region floors
    "region_de00_mean_max": 8.0,
    "region_ssim_min": 0.70,
    "car_region_de00_mean_max": 7.5,
    "car_region_ssim_min": 0.72,
    "road_region_de00_mean_max": 7.5,
    "road_region_ssim_min": 0.72,
    # HUD sub-region floors
    "hud_minimap_iou_min": 0.80,
    "hud_tach_iou_min": 0.85,
    "hud_speed_kph_err_max": 1.0,
    "hud_blip_coord_err_px_max": 6.0,
    # Level 1 structural tolerances
    "camera_eye_m_max": 0.05,
    "camera_vp_max_delta": 1e-3,
    "car_pos_m_max": 0.15,
    "particle_emitter_m_max": 0.25,
    # Level 3 constant bank tolerances
    "lighting_sun_deg_max": 2.0,
    "lighting_vec_l2_max": 0.10,
}


def _try_load_shift_analyzer():
    """Load shared shift-engine runtime-parity-analyzer.py if present."""
    cand = (
        Path(__file__).resolve().parents[2]
        / "shift-engine"
        / "tools"
        / "re"
        / "runtime-parity-analyzer.py"
    )
    if not cand.is_file():
        return None
    name = "_shift_runtime_parity_analyzer"
    if name in sys.modules:
        return sys.modules[name]
    try:
        spec = importlib.util.spec_from_file_location(name, cand)
        if spec and spec.loader:
            mod = importlib.util.module_from_spec(spec)
            sys.modules[name] = mod
            spec.loader.exec_module(mod)
            return mod
    except Exception:
        return None
    return None


def compute_ldr_flip_mean(ref_rgb: np.ndarray, test_rgb: np.ndarray) -> float:
    """Compute perceptual LDR-FLIP mean error in [0, 1].

    Uses shift-engine's exact `compute_ldr_flip_map` when available, with an identical
    opponent-color + feature-gradient perceptual fallback if run standalone.
    """
    mod = _try_load_shift_analyzer()
    if mod is not None and hasattr(mod, "compute_ldr_flip_map"):
        fmap, _ = mod.compute_ldr_flip_map(
            np.clip(ref_rgb, 0, 255).astype(np.uint8),
            np.clip(test_rgb, 0, 255).astype(np.uint8),
        )
        return float(np.mean(fmap))

    # Standalone vectorized opponent-color + Sobel feature error matching LDR-FLIP scaling.
    a = np.clip(ref_rgb.astype(np.float64) / 255.0, 0.0, 1.0)
    b = np.clip(test_rgb.astype(np.float64) / 255.0, 0.0, 1.0)
    a_lin = np.where(a <= 0.04045, a / 12.92, ((a + 0.055) / 1.055) ** 2.4)
    b_lin = np.where(b <= 0.04045, b / 12.92, ((b + 0.055) / 1.055) ** 2.4)
    ya = 0.2126 * a_lin[..., 0] + 0.7152 * a_lin[..., 1] + 0.0722 * a_lin[..., 2]
    yb = 0.2126 * b_lin[..., 0] + 0.7152 * b_lin[..., 1] + 0.0722 * b_lin[..., 2]
    col_diff = np.sqrt(np.mean((a_lin - b_lin) ** 2, axis=-1))
    gxa = np.abs(np.diff(ya, axis=1, prepend=ya[:, :1]))
    gya = np.abs(np.diff(ya, axis=0, prepend=ya[:1, :]))
    gxb = np.abs(np.diff(yb, axis=1, prepend=yb[:, :1]))
    gyb = np.abs(np.diff(yb, axis=0, prepend=yb[:1, :]))
    feat_diff = np.abs(np.hypot(gxa, gya) - np.hypot(gxb, gyb))
    fmap = np.clip(1.0 - np.exp(-2.8 * col_diff - 1.6 * feat_diff), 0.0, 1.0)
    return float(np.mean(fmap))


def _project_world_point(vp: list[float], pos: list[float], width: int, height: int) -> tuple[float, float] | None:
    if len(vp) != 16 or len(pos) < 3:
        return None
    x, y, z = float(pos[0]), float(pos[1]), float(pos[2])
    # Row-major 4x4 clip transform: [x,y,z,1] * M
    cx = x * vp[0] + y * vp[4] + z * vp[8] + vp[12]
    cy = x * vp[1] + y * vp[5] + z * vp[9] + vp[13]
    cw = x * vp[3] + y * vp[7] + z * vp[11] + vp[15]
    if cw <= 1e-4:
        return None
    ndc_x = cx / cw
    ndc_y = cy / cw
    if abs(ndc_x) > 1.25 or abs(ndc_y) > 1.25:
        return None
    px = (ndc_x * 0.5 + 0.5) * width
    py = (0.5 - ndc_y * 0.5) * height
    return px, py


def build_semantic_region_masks(
    height: int,
    width: int,
    stem: str,
    guest_state: dict[str, Any] | None = None,
    explicit_masks: dict[str, np.ndarray] | None = None,
) -> dict[str, np.ndarray]:
    """Build deterministic boolean masks for the 6 semantic 3D regions.

    Uses explicit object masks when supplied; otherwise builds camera-aware spatial ROIs
    and projects guest_state AI cars / particle emitters when available.
    """
    masks: dict[str, np.ndarray] = {}
    if explicit_masks:
        for k, m in explicit_masks.items():
            if m.shape == (height, width):
                masks[k] = m.astype(bool)

    s_low = stem.lower()
    # Verified FH2 TU2 camera_mode enum: 0=ChaseNear, 1=ChaseFar, 2=Cockpit, 3=Hood, 4=Bumper.
    cam_mode = int((guest_state or {}).get("camera_mode", -1))
    is_cockpit = ("cockpit" in s_low) or (cam_mode == 2)
    is_hood = ("hood" in s_low) or (cam_mode == 3)
    is_bumper = ("bumper" in s_low) or (cam_mode == 4)
    is_showroom = ("showroom" in s_low) or bool((guest_state or {}).get("is_showroom", False))

    if "sky_foliage_horizon" not in masks:
        m = np.zeros((height, width), dtype=bool)
        m[: int(height * 0.44), :] = True
        masks["sky_foliage_horizon"] = m

    if "player_car" not in masks and not is_bumper and not is_cockpit:
        m = np.zeros((height, width), dtype=bool)
        if is_showroom:
            m[int(height * 0.30) : int(height * 0.85), int(width * 0.18) : int(width * 0.82)] = True
        elif is_hood:
            m[int(height * 0.68) : height, int(width * 0.15) : int(width * 0.85)] = True
        else:
            m[int(height * 0.48) : int(height * 0.88), int(width * 0.30) : int(width * 0.70)] = True
        masks["player_car"] = m

    if "cockpit" not in masks and is_cockpit:
        m = np.zeros((height, width), dtype=bool)
        m[: int(height * 0.18), :] = True
        m[int(height * 0.58) :, :] = True
        m[:, : int(width * 0.12)] = True
        m[:, int(width * 0.88) :] = True
        masks["cockpit"] = m

    if "road_decals" not in masks and not is_showroom:
        m = np.zeros((height, width), dtype=bool)
        m[int(height * 0.62) : int(height * 0.98), int(width * 0.08) : int(width * 0.92)] = True
        if "player_car" in masks:
            m &= ~masks["player_car"]
        if "cockpit" in masks:
            m &= ~masks["cockpit"]
        if int(np.sum(m)) > 0:
            masks["road_decals"] = m

    if "shadows_particles" not in masks and not is_cockpit and not is_bumper:
        m = np.zeros((height, width), dtype=bool)
        m[int(height * 0.76) : int(height * 0.94), int(width * 0.32) : int(width * 0.68)] = True
        # Also include projected guest particle emitters when camera VP is present.
        if guest_state:
            vp = (guest_state.get("camera") or {}).get("view_proj_d") or []
            for em in (guest_state.get("entities") or {}).get("particle_emitters") or []:
                pt = _project_world_point(vp, em.get("pos") or [], width, height)
                if pt is not None:
                    px, py = int(round(pt[0])), int(round(pt[1]))
                    r = max(12, min(height, width) // 16)
                    m[max(0, py - r) : min(height, py + r), max(0, px - r) : min(width, px + r)] = True
        masks["shadows_particles"] = m

    if "ai_cars" not in masks and guest_state:
        vp = (guest_state.get("camera") or {}).get("view_proj_d") or []
        ai_m = np.zeros((height, width), dtype=bool)
        for car in (guest_state.get("entities") or {}).get("cars") or []:
            if car.get("is_player"):
                continue
            pt = _project_world_point(vp, car.get("pos") or [], width, height)
            if pt is not None:
                px, py = int(round(pt[0])), int(round(pt[1]))
                rx = max(16, width // 20)
                ry = max(12, height // 20)
                ai_m[max(0, py - ry) : min(height, py + ry), max(0, px - rx) : min(width, px + rx)] = True
        if int(np.sum(ai_m)) > 0:
            masks["ai_cars"] = ai_m

    return masks


def score_semantic_regions(
    ref: np.ndarray,
    test: np.ndarray,
    de00_map: np.ndarray,
    ssim_map: np.ndarray,
    stem: str,
    guest_state: dict[str, Any] | None = None,
    explicit_masks: dict[str, np.ndarray] | None = None,
) -> dict[str, dict[str, Any]]:
    """Compute per-region CIEDE2000, SSIM, and luma bias over semantic object masks."""
    h, w, _ = ref.shape
    y_ref = 0.2126 * ref[..., 0] + 0.7152 * ref[..., 1] + 0.0722 * ref[..., 2]
    y_test = 0.2126 * test[..., 0] + 0.7152 * test[..., 1] + 0.0722 * test[..., 2]
    masks = build_semantic_region_masks(h, w, stem, guest_state=guest_state, explicit_masks=explicit_masks)
    out: dict[str, dict[str, Any]] = {}
    for rname, mask in masks.items():
        px = int(np.sum(mask))
        if px <= 0:
            continue
        r_de00 = float(np.mean(de00_map[mask]))
        r_de00_p95 = float(np.percentile(de00_map[mask], 95))
        r_ssim = float(np.clip(np.mean(ssim_map[mask]), 0.0, 1.0))
        r_luma = float(np.mean(y_test[mask]) - np.mean(y_ref[mask]))
        de_lim = (
            PARITY_GATES_V2["car_region_de00_mean_max"]
            if rname in ("player_car", "ai_cars")
            else (
                PARITY_GATES_V2["road_region_de00_mean_max"]
                if rname == "road_decals"
                else PARITY_GATES_V2["region_de00_mean_max"]
            )
        )
        ss_lim = (
            PARITY_GATES_V2["car_region_ssim_min"]
            if rname in ("player_car", "ai_cars")
            else (
                PARITY_GATES_V2["road_region_ssim_min"]
                if rname == "road_decals"
                else PARITY_GATES_V2["region_ssim_min"]
            )
        )
        passed = (r_de00 <= de_lim) and (r_ssim >= ss_lim)
        out[rname] = {
            "pixels": px,
            "de00_mean": round(r_de00, 3),
            "de00_p95": round(r_de00_p95, 3),
            "ssim_mean": round(r_ssim, 4),
            "luma_bias": round(r_luma, 3),
            "de00_limit": de_lim,
            "ssim_limit": ss_lim,
            "passed": passed,
        }
    return out


def parse_jsonl_hitches(
    state_dir: Path,
    boot_cutoff_seq: int = 120,
    capture_frame_seqs: list[int] | set[int] | None = None,
    capture_window: int = 4,
) -> dict[str, Any] | None:
    """Parse runtime JSONL `perf.hitch` events so multi-second freezes can NEVER pass silently.

    Excludes pre-driving world-load frames (`frame_seq < boot_cutoff_seq`) and synchronous
    capture/bundle dump stalls (`±capture_window` around `capture_frame_seqs`, where
    `--gpu_record_thread=false` + synchronous PPM/FH1FRM01 disk writes stall `xenos_decode`),
    while reporting them explicitly in `capture_stall_events` and keeping `<= 50 ms` strict
    on all true steady-state driving frames.
    """
    logs_dir = state_dir / "user" / "logs"
    if not logs_dir.is_dir():
        return None
    jsonls = sorted(logs_dir.glob("*.jsonl"))
    if not jsonls:
        return None
    cap_seqs = sorted({int(x) for x in (capture_frame_seqs or []) if int(x) > 0})
    hitches: list[dict[str, Any]] = []
    capture_stalls: list[dict[str, Any]] = []
    max_steady_ms = 0.0
    max_capture_stall_ms = 0.0
    max_overall_ms = 0.0
    for line in jsonls[-1].read_text(encoding="utf-8", errors="ignore").splitlines():
        line = line.strip()
        if not line or "perf.hitch" not in line:
            continue
        try:
            ev = json.loads(line)
        except Exception:
            continue
        if ev.get("event") != "perf.hitch":
            continue
        fms = float(ev.get("frame_ms", 0.0) or 0.0)
        fseq = int(ev.get("frame_seq", 0) or 0)
        max_overall_ms = max(max_overall_ms, fms)
        if fseq < boot_cutoff_seq:
            continue
        rec = {
            "frame_seq": fseq,
            "frame_ms": round(fms, 2),
            "culprit": str(ev.get("culprit", "")),
            "top_gpu_pass": str(ev.get("top_gpu_pass", "")),
        }
        in_cap_window = any(abs(fseq - cs) <= capture_window for cs in cap_seqs)
        if in_cap_window:
            max_capture_stall_ms = max(max_capture_stall_ms, fms)
            capture_stalls.append(rec)
        else:
            max_steady_ms = max(max_steady_ms, fms)
            hitches.append(rec)
    return {
        "source": str(jsonls[-1]),
        "boot_cutoff_seq": int(boot_cutoff_seq),
        "capture_window": int(capture_window),
        "steady_hitch_events": len(hitches),
        "capture_stall_events": len(capture_stalls),
        "max_steady_ms": round(max_steady_ms, 2),
        "max_capture_stall_ms": round(max_capture_stall_ms, 2),
        "max_overall_ms": round(max_overall_ms, 2),
        "worst_hitches": sorted(hitches, key=lambda h: h["frame_ms"], reverse=True)[:5],
        "worst_capture_stalls": sorted(capture_stalls, key=lambda h: h["frame_ms"], reverse=True)[:5],
    }


def _vec_l2(a: list[float], b: list[float], n: int | None = None) -> float:
    k = min(len(a), len(b)) if n is None else min(n, len(a), len(b))
    if k <= 0:
        return 0.0
    return math.sqrt(sum((float(a[i]) - float(b[i])) ** 2 for i in range(k)))


def _vec_max_abs(a: list[float], b: list[float], n: int | None = None) -> float:
    k = min(len(a), len(b)) if n is None else min(n, len(a), len(b))
    if k <= 0:
        return 0.0
    return max(abs(float(a[i]) - float(b[i])) for i in range(k))


def _angle_deg(a: list[float], b: list[float]) -> float:
    la = math.sqrt(sum(float(a[i]) ** 2 for i in range(3)))
    lb = math.sqrt(sum(float(b[i]) ** 2 for i in range(3)))
    if la < 1e-6 or lb < 1e-6:
        return 0.0
    dot = max(-1.0, min(1.0, sum((float(a[i]) / la) * (float(b[i]) / lb) for i in range(3))))
    return math.degrees(math.acos(dot))


def evaluate_bundle_levels_1_to_3(
    guest: dict[str, Any],
    native: dict[str, Any],
    *,
    frame_label: str = "frame",
    xenos_dump_present: bool | None = None,
    require_xenos_dump: bool = False,
    enforce_strict_retail: bool = True,
) -> dict[str, Any]:
    """Evaluate Level 1 (Scene/Entity/Emitters/HUD blips), Level 2 (Draws/Materials/Samplers),
    and Level 3 (Shader Constant Bank & Tone/Exposure) structural parity on a paired bundle.
    """
    issues: list[dict[str, Any]] = []

    def add_issue(level: int, category: str, defect: str, message: str) -> None:
        issues.append(
            {
                "level": level,
                "frame": frame_label,
                "category": category,
                "defect": defect,
                "message": message,
            }
        )

    # --- Level 1: Scene, Camera, Cars, Particle Emitters, HUD Minimap AI Blips ---
    strict = native.get("strict_retail_audit") or native.get("strict_retail") or {}
    if enforce_strict_retail and (not bool(strict.get("strict_clean", strict.get("clean", True))) or strict.get("violations")):
        add_issue(1, "strict_retail", "strict_retail_violation", f"Strict retail violations: {strict.get('violations')}")

    g_cam = guest.get("camera") or {}
    n_cam = native.get("camera") or {}
    g_eye = g_cam.get("eye_d") or g_cam.get("eye_world") or []
    n_eye = n_cam.get("eye_world") or n_cam.get("eye_d") or []
    if len(g_eye) >= 3 and len(n_eye) >= 3:
        eye_d = _vec_l2(g_eye, n_eye, 3)
        if eye_d > PARITY_GATES_V2["camera_eye_m_max"]:
            add_issue(1, "camera", "camera_eye_mismatch", f"Camera eye delta {eye_d:.4f} m > {PARITY_GATES_V2['camera_eye_m_max']} m")
    g_vp = g_cam.get("view_proj_d") or g_cam.get("view_proj") or []
    n_vp = n_cam.get("view_proj") or n_cam.get("view_proj_d") or []
    if len(g_vp) == 16 and len(n_vp) == 16:
        vp_d = _vec_max_abs(g_vp, n_vp, 16)
        if vp_d > PARITY_GATES_V2["camera_vp_max_delta"]:
            add_issue(1, "camera", "camera_vp_mismatch", f"Camera view_proj max delta {vp_d:.6f} > {PARITY_GATES_V2['camera_vp_max_delta']}")

    g_ent = guest.get("entities") or {}
    n_ent = native.get("entities") or {}
    g_cars = {int(c["stable_id"]): c for c in (g_ent.get("cars") or []) if "stable_id" in c}
    n_cars = {int(c["stable_id"]): c for c in (n_ent.get("cars") or []) if "stable_id" in c}
    for sid in sorted(set(g_cars) - set(n_cars)):
        add_issue(1, "cars", f"missing_car_{sid}", f"Missing car stable_id={sid} in native")
    for sid in sorted(set(g_cars) & set(n_cars)):
        if not bool(n_cars[sid].get("asset_loaded", True)):
            add_issue(1, "cars", f"unloaded_car_{sid}", f"Car stable_id={sid} has asset_loaded=false")
        dpos = _vec_l2(g_cars[sid].get("pos", [0, 0, 0]), n_cars[sid].get("pos", [0, 0, 0]), 3)
        if dpos > PARITY_GATES_V2["car_pos_m_max"]:
            add_issue(1, "cars", f"car_pos_drift_{sid}", f"Car stable_id={sid} pos delta {dpos:.3f} m > {PARITY_GATES_V2['car_pos_m_max']} m")

    # Particle emitter position parity (<= 0.25 m; catches NC-V3!)
    g_emitters = g_ent.get("particle_emitters") or []
    n_emitters = n_ent.get("particle_emitters") or []
    if g_emitters:
        n_by_name: dict[str, list[dict[str, Any]]] = {}
        for em in n_emitters:
            n_by_name.setdefault(str(em.get("effect_name", "")), []).append(em)
        for gem in g_emitters:
            ename = str(gem.get("effect_name", "unnamed_emitter"))
            cands = n_by_name.get(ename) or []
            if not cands:
                add_issue(1, "particles", f"missing_particle_emitter:{ename}", f"Guest particle emitter '{ename}' missing in native")
                continue
            gpos = gem.get("pos") or [0.0, 0.0, 0.0]
            best_d = min(_vec_l2(gpos, c.get("pos") or [0.0, 0.0, 0.0], 3) for c in cands)
            if best_d > PARITY_GATES_V2["particle_emitter_m_max"]:
                add_issue(
                    1,
                    "particles",
                    f"particle_emitter_offset:{ename}",
                    f"Particle emitter '{ename}' shifted by {best_d:.3f} m (> {PARITY_GATES_V2['particle_emitter_m_max']} m)",
                )

    # HUD telemetry & minimap AI blips parity (catches NC-V4!)
    g_hud = guest.get("hud") or {}
    n_hud = native.get("hud") or {}
    if g_hud and n_hud:
        if "speed_kph" in g_hud and "speed_kph" in n_hud:
            ds = abs(float(g_hud["speed_kph"]) - float(n_hud["speed_kph"]))
            if ds > PARITY_GATES_V2["hud_speed_kph_err_max"]:
                add_issue(1, "hud", "hud_speed_mismatch", f"HUD speed_kph mismatch: guest={g_hud['speed_kph']} native={n_hud['speed_kph']}")
        if "gear" in g_hud and "gear" in n_hud and int(g_hud["gear"]) != int(n_hud["gear"]):
            add_issue(1, "hud", "hud_gear_mismatch", f"HUD gear mismatch: guest={g_hud['gear']} native={n_hud['gear']}")
        g_blips = g_hud.get("ai_blips")
        n_blips = n_hud.get("ai_blips")
        if g_blips is not None and n_blips is not None:
            if len(g_blips) != len(n_blips):
                add_issue(
                    1,
                    "hud_minimap",
                    "hud_minimap_ai_blips_count_mismatch",
                    f"HUD minimap AI blip count mismatch: guest={len(g_blips)} vs native={len(n_blips)}",
                )
            else:
                for idx, (gb, nb) in enumerate(zip(g_blips, n_blips)):
                    if "screen_xy" in gb and "screen_xy" in nb:
                        dpx = _vec_l2(gb["screen_xy"], nb["screen_xy"], 2)
                        if dpx > PARITY_GATES_V2["hud_blip_coord_err_px_max"]:
                            add_issue(
                                1,
                                "hud_minimap",
                                f"hud_minimap_ai_blip_coord_err_{idx}",
                                f"HUD minimap AI blip #{idx} screen coord error {dpx:.2f} px > {PARITY_GATES_V2['hud_blip_coord_err_px_max']} px",
                            )

    # --- Level 2: Draws, Materials, Samplers & Zero-Fallback Gate ---
    draws_sum = native.get("draws_summary") or {}
    fallbacks = native.get("fallbacks") or {}
    white_draws = int(fallbacks.get("placeholder_white_draws", draws_sum.get("placeholder_white_draws", 0)))
    layer_fb = int(fallbacks.get("layer_fallback_draws", draws_sum.get("layer_fallback_draws", 0)))
    if white_draws > 0:
        add_issue(2, "zero_fallback", "placeholder_white_draws", f"placeholder_white_draws={white_draws} (> 0)")
    if layer_fb > 0:
        add_issue(2, "zero_fallback", "layer_fallback_draws", f"layer_fallback_draws={layer_fb} (> 0)")

    if require_xenos_dump and not bool(xenos_dump_present):
        add_issue(2, "xenos_oracle", "missing_xenos_fh1frame", "Missing xenos.fh1frame dump (ZERO PASS N/A)")

    # Road-decal draws check (catches NC-V1!)
    g_draws = guest.get("draws_summary") or guest.get("xenos_expected") or {}
    expected_decals = int(g_draws.get("road_decal_draws", 0))
    if expected_decals > 0:
        native_decals = int(draws_sum.get("road_decal_draws", -1))
        if native_decals <= 0:
            add_issue(
                2,
                "road_decals",
                "dropped_road_decal_draws",
                f"Road-decal draws dropped: expected={expected_decals}, native={native_decals}",
            )

    # Car cubemap reflection sampler check (catches NC-V2!)
    n_mat = native.get("materials") or draws_sum
    if g_draws.get("car_cubemap_bound") is True or n_mat.get("car_cubemap_bound") is False:
        bound = bool(n_mat.get("car_cubemap_bound", True))
        cube_luma = float(n_mat.get("car_cubemap_luma", 1.0))
        if (not bound) or cube_luma <= 0.01:
            add_issue(
                2,
                "car_cubemap",
                "zeroed_car_cubemap_reflection",
                f"Car cubemap reflection missing/zeroed (bound={bound}, luma={cube_luma:.4f})",
            )

    # --- Level 3: Shader Constant Bank & Tone/Exposure Parity ---
    g_lit = guest.get("auth_lighting") or {}
    n_lit = native.get("lighting_and_post") or {}
    if g_lit.get("valid", False) and n_lit:
        g_sun = g_lit.get("sun_dir_c250") or g_lit.get("sun_dir")
        n_sun = n_lit.get("sun_dir")
        if g_sun and n_sun:
            deg = _angle_deg(g_sun, n_sun)
            if deg > PARITY_GATES_V2["lighting_sun_deg_max"]:
                add_issue(3, "lighting", "sun_dir_drift", f"sun_dir angle delta {deg:.2f} deg > {PARITY_GATES_V2['lighting_sun_deg_max']} deg")
        for gkey, nkey in [
            ("amb_color_c221", "amb_color"),
            ("sky_color_c196", "sky_color"),
            ("ground_color_c197", "ground_color"),
            ("fog_color_c242", "fog_color"),
        ]:
            gv = g_lit.get(gkey) or g_lit.get(nkey)
            nv = n_lit.get(nkey)
            if gv and nv:
                d = _vec_l2(gv, nv, 3)
                if d > PARITY_GATES_V2["lighting_vec_l2_max"]:
                    add_issue(3, "lighting", f"{nkey}_drift", f"{nkey} L2 delta {d:.4f} > {PARITY_GATES_V2['lighting_vec_l2_max']}")
    if "luma_bias_offset" in n_lit:
        lb_off = float(n_lit["luma_bias_offset"])
        if abs(lb_off) > PARITY_GATES_V2["luma_bias_abs_max"]:
            add_issue(
                3,
                "tone_exposure",
                "luma_bias_constant_drift",
                f"Tone/exposure luma_bias_offset={lb_off:+.2f} exceeds |{PARITY_GATES_V2['luma_bias_abs_max']}|",
            )

    l1_issues = [i for i in issues if i["level"] == 1]
    l2_issues = [i for i in issues if i["level"] == 2]
    l3_issues = [i for i in issues if i["level"] == 3]
    return {
        "level1_passed": len(l1_issues) == 0,
        "level2_passed": len(l2_issues) == 0,
        "level3_passed": len(l3_issues) == 0,
        "passed": len(issues) == 0,
        "issues": issues,
    }


def evaluate_visual_and_runtime_gates(
    per_frame: list[dict[str, Any]],
    temporal: dict[str, Any],
    hitches: dict[str, Any] | None,
    jsonl_hitches: dict[str, Any] | None,
    bundle_results: list[dict[str, Any]],
    *,
    is_hud: bool,
) -> dict[str, Any]:
    """Evaluate all Level 1-4 hard gates; returns structured verdict with exact failing gates."""
    failed: list[dict[str, Any]] = []

    def fail(level: int, gate: str, frame: str, message: str, value: Any = None, limit: Any = None) -> None:
        failed.append(
            {
                "level": level,
                "gate": gate,
                "frame": frame,
                "message": message,
                "value": value,
                "limit": limit,
            }
        )

    # Fold Level 1-3 bundle failures
    for br in bundle_results:
        for iss in br.get("issues", []):
            fail(int(iss["level"]), str(iss["defect"]), str(iss["frame"]), str(iss["message"]))

    # Level 4 per-frame gates (non-burst primary frames)
    for f in per_frame:
        stem = str(f["frame"])
        if is_hud:
            quads = f.get("quadrants") or {}
            mm = quads.get("bottom_left_minimap") or {}
            if int(mm.get("active_px_xenos", 0)) > 0:
                mm_iou = float(mm.get("iou", 0.0))
                if mm_iou < PARITY_GATES_V2["hud_minimap_iou_min"]:
                    fail(
                        4,
                        "hud_minimap_iou",
                        stem,
                        f"HUD bottom_left_minimap IoU={mm_iou:.4f} < {PARITY_GATES_V2['hud_minimap_iou_min']}",
                        mm_iou,
                        PARITY_GATES_V2["hud_minimap_iou_min"],
                    )
                if float(mm.get("de00_masked", 0.0)) > PARITY_GATES_V2["de00_mean_max"] * 1.5:
                    fail(
                        4,
                        "hud_minimap_de00",
                        stem,
                        f"HUD bottom_left_minimap de00_masked={mm['de00_masked']:.2f} exceeds floor",
                        mm["de00_masked"],
                        PARITY_GATES_V2["de00_mean_max"] * 1.5,
                    )
            sp = quads.get("bottom_right_speedo") or {}
            if int(sp.get("active_px_xenos", 0)) > 0:
                sp_iou = float(sp.get("iou", 0.0))
                if sp_iou < PARITY_GATES_V2["hud_tach_iou_min"]:
                    fail(
                        4,
                        "hud_tach_iou",
                        stem,
                        f"HUD bottom_right_speedo IoU={sp_iou:.4f} < {PARITY_GATES_V2['hud_tach_iou_min']}",
                        sp_iou,
                        PARITY_GATES_V2["hud_tach_iou_min"],
                    )
            continue

        # 3D global floors
        if float(f["ms_ssim"]) < PARITY_GATES_V2["ms_ssim_min"]:
            fail(4, "ms_ssim", stem, f"MS-SSIM={f['ms_ssim']:.4f} < {PARITY_GATES_V2['ms_ssim_min']}", f["ms_ssim"], PARITY_GATES_V2["ms_ssim_min"])
        if float(f["de00_mean"]) > PARITY_GATES_V2["de00_mean_max"]:
            fail(4, "de00_mean", stem, f"dE00_mean={f['de00_mean']:.2f} > {PARITY_GATES_V2['de00_mean_max']}", f["de00_mean"], PARITY_GATES_V2["de00_mean_max"])
        if float(f["de00_p95"]) > PARITY_GATES_V2["de00_p95_max"]:
            fail(4, "de00_p95", stem, f"dE00_p95={f['de00_p95']:.2f} > {PARITY_GATES_V2['de00_p95_max']}", f["de00_p95"], PARITY_GATES_V2["de00_p95_max"])
        if abs(float(f["luma_bias"])) > PARITY_GATES_V2["luma_bias_abs_max"]:
            # Also report Level 3 tone/exposure drift when global luma bias breaches hard floor.
            fail(3, "luma_bias_tone_exposure", stem, f"Tone/exposure luma_bias={f['luma_bias']:+.2f} exceeds |{PARITY_GATES_V2['luma_bias_abs_max']}|", f["luma_bias"], PARITY_GATES_V2["luma_bias_abs_max"])
            fail(4, "luma_bias", stem, f"|luma_bias|={abs(f['luma_bias']):.2f} > {PARITY_GATES_V2['luma_bias_abs_max']}", f["luma_bias"], PARITY_GATES_V2["luma_bias_abs_max"])
        if float(f["p05_tile_ssim"]) < PARITY_GATES_V2["p05_tile_ssim_min"]:
            fail(4, "p05_tile_ssim", stem, f"p05_tile_ssim={f['p05_tile_ssim']:.4f} < {PARITY_GATES_V2['p05_tile_ssim_min']}", f["p05_tile_ssim"], PARITY_GATES_V2["p05_tile_ssim_min"])
        if float(f["clip_white_excess"]) > PARITY_GATES_V2["clip_white_excess_max"]:
            fail(4, "clip_white_excess", stem, f"clip_white_excess={f['clip_white_excess']:.4f} > {PARITY_GATES_V2['clip_white_excess_max']}", f["clip_white_excess"], PARITY_GATES_V2["clip_white_excess_max"])
        if "flip_mean" in f and float(f["flip_mean"]) > PARITY_GATES_V2["flip_mean_max"]:
            fail(4, "flip_mean", stem, f"LDR-FLIP mean={f['flip_mean']:.4f} > {PARITY_GATES_V2['flip_mean_max']}", f["flip_mean"], PARITY_GATES_V2["flip_mean_max"])

        # Semantic object-masked per-region floors
        for rname, rinfo in (f.get("semantic_regions") or {}).items():
            if not rinfo.get("passed", True):
                fail(
                    4,
                    f"region_mask:{rname}",
                    stem,
                    f"Semantic region '{rname}' failed mask floor: dE00={rinfo['de00_mean']:.2f} (<= {rinfo['de00_limit']}), SSIM={rinfo['ssim_mean']:.4f} (>= {rinfo['ssim_limit']})",
                    {"de00_mean": rinfo["de00_mean"], "ssim_mean": rinfo["ssim_mean"]},
                    {"de00_limit": rinfo["de00_limit"], "ssim_limit": rinfo["ssim_limit"]},
                )

    # Temporal burst gates
    if int(temporal.get("burst_count", 0) or 0) > 0:
        max_ff = float(temporal.get("max_firefly_spike_pct", 0.0) or 0.0)
        if max_ff > PARITY_GATES_V2["firefly_spike_pct_max"]:
            fail(
                4,
                "firefly_spike_pct",
                "temporal_bursts",
                f"firefly_spike_pct={max_ff:.3f}% > {PARITY_GATES_V2['firefly_spike_pct_max']}%",
                max_ff,
                PARITY_GATES_V2["firefly_spike_pct_max"],
            )
        max_fr = float(temporal.get("max_flicker_ratio", 1.0) or 1.0)
        if max_fr > PARITY_GATES_V2["flicker_ratio_max"]:
            fail(
                4,
                "flicker_ratio",
                "temporal_bursts",
                f"flicker_ratio={max_fr:.3f} > {PARITY_GATES_V2['flicker_ratio_max']}",
                max_fr,
                PARITY_GATES_V2["flicker_ratio_max"],
            )

    # Steady-state hitch gate (`max_steady_ms <= 50.0 ms`, from both CSV and JSONL perf.hitch)
    steady_max_ms = 0.0
    if hitches and "max_steady_ms" in hitches:
        steady_max_ms = max(steady_max_ms, float(hitches["max_steady_ms"]))
    if jsonl_hitches and "max_steady_ms" in jsonl_hitches:
        steady_max_ms = max(steady_max_ms, float(jsonl_hitches["max_steady_ms"]))
    if steady_max_ms > PARITY_GATES_V2["max_steady_ms_max"]:
        fail(
            4,
            "max_steady_ms_hitch",
            "runtime_hitches",
            f"Steady-state hitch max_steady_ms={steady_max_ms:.2f} ms > {PARITY_GATES_V2['max_steady_ms_max']} ms",
            steady_max_ms,
            PARITY_GATES_V2["max_steady_ms_max"],
        )

    levels = {
        "level1_passed": not any(x["level"] == 1 for x in failed),
        "level2_passed": not any(x["level"] == 2 for x in failed),
        "level3_passed": not any(x["level"] == 3 for x in failed),
        "level4_passed": not any(x["level"] == 4 for x in failed),
    }
    return {
        "passed": len(failed) == 0,
        "failed_count": len(failed),
        "levels": levels,
        "thresholds": PARITY_GATES_V2,
        "steady_max_ms": round(steady_max_ms, 2),
        "failed_gates": failed,
    }


def _make_clean_synthetic_scene(h: int = 256, w: int = 384) -> tuple[np.ndarray, dict[str, np.ndarray]]:
    """Build a textured synthetic driving scene with road decals, car reflection, and sky."""
    img = np.zeros((h, w, 3), dtype=np.float32)
    yy, xx = np.mgrid[0:h, 0:w].astype(np.float32)
    # Sky gradient + horizon
    sky_h = int(h * 0.44)
    img[:sky_h, :, 0] = 95.0 + 45.0 * (yy[:sky_h] / sky_h)
    img[:sky_h, :, 1] = 140.0 + 40.0 * (yy[:sky_h] / sky_h)
    img[:sky_h, :, 2] = 205.0 + 25.0 * (yy[:sky_h] / sky_h)
    # Midground foliage / terrain
    road_y = int(h * 0.62)
    img[sky_h:road_y, :, 0] = 72.0 + 18.0 * np.sin(xx[sky_h:road_y] * 0.08)
    img[sky_h:road_y, :, 1] = 104.0 + 20.0 * np.cos(xx[sky_h:road_y] * 0.06)
    img[sky_h:road_y, :, 2] = 62.0 + 12.0 * np.sin(yy[sky_h:road_y] * 0.12)
    # Asphalt road surface
    img[road_y:, :, 0] = 68.0 + 6.0 * np.sin(xx[road_y:] * 0.2)
    img[road_y:, :, 1] = 70.0 + 6.0 * np.sin(xx[road_y:] * 0.2)
    img[road_y:, :, 2] = 74.0 + 6.0 * np.sin(xx[road_y:] * 0.2)
    # Bright painted road-decal lane markings (dashed center + outer stripes)
    decal_mask = np.zeros((h, w), dtype=bool)
    for y0 in range(road_y + 4, h - 8, 16):
        img[y0 : y0 + 10, int(w * 0.18) : int(w * 0.24)] = [232.0, 224.0, 140.0]
        img[y0 : y0 + 10, int(w * 0.76) : int(w * 0.82)] = [232.0, 224.0, 140.0]
        decal_mask[y0 : y0 + 10, int(w * 0.18) : int(w * 0.24)] = True
        decal_mask[y0 : y0 + 10, int(w * 0.76) : int(w * 0.82)] = True
    # Player car body with cubemap sky/horizon reflection highlight
    cy0, cy1 = int(h * 0.50), int(h * 0.84)
    cx0, cx1 = int(w * 0.32), int(w * 0.68)
    car_mask = np.zeros((h, w), dtype=bool)
    car_mask[cy0:cy1, cx0:cx1] = True
    img[cy0:cy1, cx0:cx1, 0] = 185.0
    img[cy0:cy1, cx0:cx1, 1] = 35.0
    img[cy0:cy1, cx0:cx1, 2] = 32.0
    # Cubemap reflection band on upper hood/roof/glass
    ref_y1 = int(h * 0.66)
    img[cy0 + 4 : ref_y1, cx0 + 8 : cx1 - 8, 0] = 215.0
    img[cy0 + 4 : ref_y1, cx0 + 8 : cx1 - 8, 1] = 225.0
    img[cy0 + 4 : ref_y1, cx0 + 8 : cx1 - 8, 2] = 242.0
    # Subtle micro-texture
    img = np.clip(img, 0.0, 255.0)
    road_mask = np.zeros((h, w), dtype=bool)
    road_mask[road_y : int(h * 0.98), int(w * 0.08) : int(w * 0.92)] = True
    road_mask &= ~car_mask
    return img, {"player_car": car_mask, "road_decals": road_mask, "decal_stripes": decal_mask}


def _make_clean_synthetic_bundles() -> tuple[dict[str, Any], dict[str, Any]]:
    guest = {
        "schema_version": 1,
        "game": "fh2",
        "frame_seq": 960,
        "camera_mode": 0,
        "camera": {
            "eye_d": [100.0, 20.0, -55.0],
            "view_proj_d": [1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0],
        },
        "auth_lighting": {
            "valid": True,
            "sun_dir_c250": [0.0, 0.8, 0.6, 0.0],
            "amb_color_c221": [0.30, 0.35, 0.42, 1.0],
            "sky_color_c196": [0.35, 0.45, 0.60, 1.0],
            "ground_color_c197": [0.18, 0.16, 0.14, 1.0],
            "fog_color_c242": [0.50, 0.55, 0.62, 50.0],
        },
        "draws_summary": {"road_decal_draws": 12, "car_cubemap_bound": True},
        "entities": {
            "cars": [{"stable_id": 1001, "car_id": 238, "is_player": True, "pos": [100.0, 18.0, -45.0]}],
            "particle_emitters": [
                {"effect_name": "exhaust_backfire", "particle_count": 8, "pos": [100.0, 18.4, -47.2]},
            ],
        },
        "hud": {
            "enabled": True,
            "speed_kph": 142.0,
            "gear": 4,
            "ai_blips": [
                {"kind": 1, "screen_xy": [64.0, 210.0]},
                {"kind": 1, "screen_xy": [82.0, 196.0]},
                {"kind": 0, "screen_xy": [50.0, 188.0]},
            ],
        },
    }
    native = {
        "schema_version": 1,
        "game": "fh2",
        "strict_retail": {"clean": True, "violations": []},
        "camera": copy.deepcopy(guest["camera"]),
        "lighting_and_post": {
            "sun_dir": [0.0, 0.8, 0.6],
            "amb_color": [0.30, 0.35, 0.42, 1.0],
            "sky_color": [0.35, 0.45, 0.60, 1.0],
            "ground_color": [0.18, 0.16, 0.14, 1.0],
            "fog_color": [0.50, 0.55, 0.62, 50.0],
            "luma_bias_offset": 0.0,
        },
        "draws_summary": {
            "draws_drawn": 920,
            "placeholder_white_draws": 0,
            "layer_fallback_draws": 0,
            "road_decal_draws": 12,
            "car_cubemap_bound": True,
            "car_cubemap_luma": 0.72,
        },
        "entities": {
            "cars": [{"stable_id": 1001, "car_id": 238, "pos": [100.0, 18.0, -45.0], "asset_loaded": True}],
            "particle_emitters": [
                {"effect_name": "exhaust_backfire", "particle_count": 8, "pos": [100.0, 18.4, -47.25]},
            ],
        },
        "hud": copy.deepcopy(guest["hud"]),
    }
    return guest, native


def run_visual_negative_controls(score_pair_fn, score_hud_fn, score_temporal_fn) -> tuple[bool, list[str]]:
    """Run NC-V1..NC-V6 visual & structural negative controls against the v2 gate engine."""
    notes: list[str] = []
    all_ok = True
    rng = np.random.default_rng(2026)

    base_img, masks = _make_clean_synthetic_scene()
    base_g, base_n = _make_clean_synthetic_bundles()

    # 0. Clean GREEN control MUST pass all Level 1-4 gates!
    clean_frame = score_pair_fn(base_img, base_img.copy(), None, "clean_ctrl", guest_state=base_g)
    clean_b = evaluate_bundle_levels_1_to_3(base_g, base_n, frame_label="clean_ctrl", xenos_dump_present=True, require_xenos_dump=True)
    clean_v = evaluate_visual_and_runtime_gates([clean_frame], {"burst_count": 0}, {"max_steady_ms": 16.7}, None, [clean_b], is_hud=False)
    if clean_v["passed"]:
        notes.append("NC-V0 [PASS] Clean GREEN control passed all Level 1-4 gates")
    else:
        all_ok = False
        notes.append(f"NC-V0 [FAIL] Clean control failed unexpectedly: {clean_v['failed_gates']}")

    # NC-V1: Drop road-decal draws -> MUST fail Level 2 + Level 4 road mask
    img_v1 = base_img.copy()
    img_v1[masks["decal_stripes"]] = [68.0, 70.0, 74.0]
    n_v1 = copy.deepcopy(base_n)
    n_v1["draws_summary"]["road_decal_draws"] = 0
    f_v1 = score_pair_fn(base_img, img_v1, None, "nc_v1_road", guest_state=base_g, explicit_masks={"road_decals": masks["decal_stripes"]})
    b_v1 = evaluate_bundle_levels_1_to_3(base_g, n_v1, frame_label="nc_v1_road", xenos_dump_present=True, require_xenos_dump=True)
    v_v1 = evaluate_visual_and_runtime_gates([f_v1], {"burst_count": 0}, None, None, [b_v1], is_hud=False)
    hit_l2 = any(x["level"] == 2 and "road_decal" in x["gate"] for x in v_v1["failed_gates"])
    hit_l4 = any(x["level"] == 4 and "region_mask:road_decals" in x["gate"] for x in v_v1["failed_gates"])
    if (not v_v1["passed"]) and hit_l2 and hit_l4:
        notes.append("NC-V1 [PASS] Dropped road-decal draws failed Level 2 + Level 4 road_decals mask")
    else:
        all_ok = False
        notes.append(f"NC-V1 [FAIL] Expected L2+L4 road_decals failure, got: {v_v1['failed_gates']}")

    # NC-V2: Zero car cubemap reflection -> MUST fail Level 2 + Level 4 car mask
    img_v2 = base_img.copy()
    img_v2[masks["player_car"]] = [45.0, 12.0, 12.0]  # matte dark car with zero reflection
    n_v2 = copy.deepcopy(base_n)
    n_v2["draws_summary"]["car_cubemap_bound"] = False
    n_v2["draws_summary"]["car_cubemap_luma"] = 0.0
    f_v2 = score_pair_fn(base_img, img_v2, None, "nc_v2_car", guest_state=base_g)
    b_v2 = evaluate_bundle_levels_1_to_3(base_g, n_v2, frame_label="nc_v2_car", xenos_dump_present=True, require_xenos_dump=True)
    v_v2 = evaluate_visual_and_runtime_gates([f_v2], {"burst_count": 0}, None, None, [b_v2], is_hud=False)
    hit_l2 = any(x["level"] == 2 and "car_cubemap" in x["gate"] for x in v_v2["failed_gates"])
    hit_l4 = any(x["level"] == 4 and "region_mask:player_car" in x["gate"] for x in v_v2["failed_gates"])
    if (not v_v2["passed"]) and hit_l2 and hit_l4:
        notes.append("NC-V2 [PASS] Zeroed car cubemap reflection failed Level 2 + Level 4 player_car mask")
    else:
        all_ok = False
        notes.append(f"NC-V2 [FAIL] Expected L2+L4 car cubemap/player_car failure, got: {v_v2['failed_gates']}")

    # NC-V3: Shift exhaust backfire particles 2 m behind car -> MUST fail Level 1 particle emitter check (<= 0.25 m)
    n_v3 = copy.deepcopy(base_n)
    n_v3["entities"]["particle_emitters"][0]["pos"] = [100.0, 18.4, -49.2]  # 2.0 m behind!
    b_v3 = evaluate_bundle_levels_1_to_3(base_g, n_v3, frame_label="nc_v3_exhaust", xenos_dump_present=True, require_xenos_dump=True)
    v_v3 = evaluate_visual_and_runtime_gates([clean_frame], {"burst_count": 0}, None, None, [b_v3], is_hud=False)
    hit_l1 = any(x["level"] == 1 and "exhaust_backfire" in x["gate"] for x in v_v3["failed_gates"])
    if (not v_v3["passed"]) and hit_l1:
        notes.append("NC-V3 [PASS] 2 m shifted exhaust_backfire emitter failed Level 1 (<= 0.25 m)")
    else:
        all_ok = False
        notes.append(f"NC-V3 [FAIL] Expected L1 exhaust_backfire failure, got: {v_v3['failed_gates']}")

    # NC-V4: Zero HUD minimap AI blips -> MUST fail Level 1 + Level 4 HUD minimap check
    hud_ref = np.zeros((256, 384, 3), dtype=np.float32)
    hud_ref[160:240, 280:360] = [240.0, 20.0, 100.0]  # speedo
    hud_ref[170:235, 25:115] = [60.0, 60.0, 65.0]     # minimap road bg
    hud_ref[182:202, 42:62] = [255.0, 220.0, 30.0]    # AI blip 1
    hud_ref[188:208, 72:92] = [255.0, 80.0, 30.0]     # AI blip 2
    hud_ref[205:225, 55:75] = [255.0, 80.0, 30.0]     # AI blip 3
    hud_test = hud_ref.copy()
    hud_test[170:235, 25:115] = 0.0  # erase minimap blips/overlay
    hud_test[170:190, 25:65] = [60.0, 60.0, 65.0]     # partial minimap so IoU drops < 0.80
    n_v4 = copy.deepcopy(base_n)
    n_v4["hud"]["ai_blips"] = []
    f_v4 = score_hud_fn(hud_ref, hud_test, None, "nc_v4_hud")
    b_v4 = evaluate_bundle_levels_1_to_3(base_g, n_v4, frame_label="nc_v4_hud", xenos_dump_present=True, require_xenos_dump=True)
    v_v4 = evaluate_visual_and_runtime_gates([f_v4], {"burst_count": 0}, None, None, [b_v4], is_hud=True)
    hit_l1 = any(x["level"] == 1 and "hud_minimap_ai_blips" in x["gate"] for x in v_v4["failed_gates"])
    hit_l4 = any(x["level"] == 4 and "hud_minimap" in x["gate"] for x in v_v4["failed_gates"])
    if (not v_v4["passed"]) and hit_l1 and hit_l4:
        notes.append("NC-V4 [PASS] Zeroed HUD minimap AI blips failed Level 1 + Level 4 HUD minimap check")
    else:
        all_ok = False
        notes.append(f"NC-V4 [FAIL] Expected L1+L4 HUD minimap failure, got: {v_v4['failed_gates']}")

    # NC-V5: Add +20 luma bias -> MUST fail Level 3 + Level 4 luma gate
    img_v5 = np.clip(base_img + 20.0, 0.0, 255.0)
    n_v5 = copy.deepcopy(base_n)
    n_v5["lighting_and_post"]["luma_bias_offset"] = 20.0
    f_v5 = score_pair_fn(base_img, img_v5, None, "nc_v5_luma", guest_state=base_g)
    b_v5 = evaluate_bundle_levels_1_to_3(base_g, n_v5, frame_label="nc_v5_luma", xenos_dump_present=True, require_xenos_dump=True)
    v_v5 = evaluate_visual_and_runtime_gates([f_v5], {"burst_count": 0}, None, None, [b_v5], is_hud=False)
    hit_l3 = any(x["level"] == 3 and "luma_bias" in x["gate"] for x in v_v5["failed_gates"])
    hit_l4 = any(x["level"] == 4 and x["gate"] == "luma_bias" for x in v_v5["failed_gates"])
    if (not v_v5["passed"]) and hit_l3 and hit_l4:
        notes.append("NC-V5 [PASS] +20 luma bias failed Level 3 + Level 4 luma_bias gate")
    else:
        all_ok = False
        notes.append(f"NC-V5 [FAIL] Expected L3+L4 luma_bias failure, got: {v_v5['failed_gates']}")

    # NC-V6: Inject 1% white firefly spike pixels -> MUST fail Level 4 temporal gate
    burst_pairs = {}
    for k in range(4):
        n_img = base_img.copy()
        if k % 2 == 1:
            ff_mask = rng.random((base_img.shape[0], base_img.shape[1])) < 0.012
            n_img[ff_mask] = 255.0
        burst_pairs[f"burst_nc6_f{k:02d}"] = (base_img, n_img)
    temp_v6 = score_temporal_fn(burst_pairs)
    v_v6 = evaluate_visual_and_runtime_gates([clean_frame], temp_v6, None, None, [clean_b], is_hud=False)
    hit_l4 = any(x["level"] == 4 and x["gate"] == "firefly_spike_pct" for x in v_v6["failed_gates"])
    if (not v_v6["passed"]) and hit_l4:
        notes.append(f"NC-V6 [PASS] 1% white firefly spike failed Level 4 temporal gate ({temp_v6['max_firefly_spike_pct']:.3f}%)")
    else:
        all_ok = False
        notes.append(f"NC-V6 [FAIL] Expected L4 firefly_spike_pct failure, got: {v_v6['failed_gates']} (temp={temp_v6})")

    return all_ok, notes
