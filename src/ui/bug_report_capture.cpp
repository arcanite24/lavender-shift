#include "ui/bug_report_capture.h"

#include <atomic>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <thread>
#include <vector>

#include <fmt/chrono.h>
#include <fmt/format.h>

#include <rex/cvar.h>
#include <rex/filesystem.h>
#include <rex/logging.h>
#include <rex/ui/presenter.h>

#include "diagnostics.h"
#include "diagnostics/session_recorder.h"
#include "diagnostics/session_recorder_core.h"
#include "native_audio/forzatech_audio_bridge.h"
#include "native_renderer/forzatech_bridge/forzatech_bridge.h"
#include "native_renderer/ui4_bridge/ui4_passive_hooks.h"
#include "ui/png_writer.h"

namespace lavender_shift::ui {
namespace {

std::atomic<bool> g_capturing{false};

std::string JsonEscape(std::string_view s) {
  return diagnostics::SessionRecorderCore::JsonEscape(s);
}

bool WriteFileBytes(const std::filesystem::path& p, const std::vector<uint8_t>& bytes) {
  std::error_code ec;
  if (p.has_parent_path()) std::filesystem::create_directories(p.parent_path(), ec);
  std::ofstream f(p, std::ios::binary | std::ios::trunc);
  f.write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
  return bool(f);
}

bool WriteText(const std::filesystem::path& p, const std::string& text) {
  std::error_code ec;
  if (p.has_parent_path()) std::filesystem::create_directories(p.parent_path(), ec);
  std::ofstream f(p, std::ios::binary | std::ios::trunc);
  f.write(text.data(), std::streamsize(text.size()));
  return bool(f);
}

void SliceHalfRgba(const rex::ui::RawImage& src, uint32_t x_off, uint32_t w,
                   std::vector<uint8_t>& out) {
  out.resize(size_t(w) * size_t(src.height) * 4u);
  for (uint32_t y = 0u; y < src.height; ++y) {
    const uint8_t* row_src = src.data.data() + size_t(y) * src.stride + size_t(x_off) * 4u;
    uint8_t* row_dst = out.data() + size_t(y) * size_t(w) * 4u;
    std::memcpy(row_dst, row_src, size_t(w) * 4u);
  }
}

void WriteSidecarSnapshots(const std::filesystem::path& out_dir, uint64_t frame_seq,
                           const char* world_name, const char* car_media, uint32_t camera_mode,
                           const double world_pos[3], uint32_t nat_frames, uint32_t xen_frames,
                           bool deep) {
  namespace fa = lavender_shift::native_audio::forzatech_audio_bridge;
  namespace ui4 = lavender_shift::native_renderer::ui4_bridge;

  fa::AudioSessionState aud{};
  fa::GetAudioSessionState(aud);
  const std::string aud_json = fmt::format(
      "{{\n"
      "  \"ready\": {},\n"
      "  \"active\": {},\n"
      "  \"in_tunnel\": {},\n"
      "  \"radio_off\": {},\n"
      "  \"radio_station\": {},\n"
      "  \"blocks_rendered\": {},\n"
      "  \"stalls\": {},\n"
      "  \"underruns\": {},\n"
      "  \"peak\": {:.4f},\n"
      "  \"avg_block_ms\": {:.4f},\n"
      "  \"active_car\": \"{}\",\n"
      "  \"now_playing\": \"{}\",\n"
      "  \"radio_station_name\": \"{}\",\n"
      "  \"radio_track\": \"{}\",\n"
      "  \"radio_artist\": \"{}\",\n"
      "  \"captured_native_frames\": {},\n"
      "  \"captured_xenos_frames\": {}\n"
      "}}\n",
      aud.ready ? "true" : "false", aud.active ? "true" : "false",
      aud.in_tunnel ? "true" : "false", aud.radio_off ? "true" : "false", aud.radio_station,
      aud.blocks_rendered, aud.stalls, aud.underruns, aud.peak, aud.avg_block_ms,
      JsonEscape(aud.active_car), JsonEscape(aud.now_playing), JsonEscape(aud.radio_station_name),
      JsonEscape(aud.radio_track), JsonEscape(aud.radio_artist), nat_frames, xen_frames);
  WriteText(out_dir / "audio_state.json", aud_json);

  auto& ui4_bridge = ui4::Ui4PassiveBridge::Instance();
  const std::string ui4_json = fmt::format(
      "{{\n"
      "  \"frame_seq\": {},\n"
      "  \"capture_enabled\": {},\n"
      "  \"native_elide_enabled\": {},\n"
      "  \"xenos_ui4_draws_elided\": {},\n"
      "  \"xenos_ui4_draws_submitted\": {},\n"
      "  \"unresolved_texture_lookups\": {}\n"
      "}}\n",
      frame_seq, ui4_bridge.IsCaptureEnabled() ? "true" : "false",
      ui4_bridge.IsNativeElideEnabled() ? "true" : "false", ui4_bridge.xenos_ui4_draws_elided(),
      ui4_bridge.xenos_ui4_draws_submitted(), ui4_bridge.textures().unresolved_count());
  WriteText(out_dir / "ui4_snapshot.json", ui4_json);

  const std::string crumb_json = fmt::format(
      "{{\n"
      "  \"game\": \"fh2\",\n"
      "  \"frame_seq\": {},\n"
      "  \"world\": \"{}\",\n"
      "  \"car\": \"{}\",\n"
      "  \"camera_mode\": {},\n"
      "  \"world_pos\": [{:.3f}, {:.3f}, {:.3f}],\n"
      "  \"deep\": {},\n"
      "  \"timestamp_utc\": \"{}\"\n"
      "}}\n",
      frame_seq, JsonEscape(world_name ? world_name : ""), JsonEscape(car_media ? car_media : ""),
      camera_mode, world_pos[0], world_pos[1], world_pos[2], deep ? "true" : "false",
      diagnostics::SessionRecorderCore::UtcTimestampIso());
  WriteText(out_dir / "replay_breadcrumb.json", crumb_json);
}

void RunBookmarkCapture(rex::ui::Presenter* presenter, BookmarkCaptureKind kind,
                        BugReportToastFn post_toast) {
  namespace fb = lavender_shift::native_renderer::forzatech_bridge;
  namespace sr = lavender_shift::diagnostics::session_recorder;

  const bool deep = (kind == BookmarkCaptureKind::kDeep);
  const bool audio_only = (kind == BookmarkCaptureKind::kAudioOnly);
  const bool session_on = sr::IsRecording();

  // Audio-only 10 s paired clip (F11 / View+X): snap instantly with zero GPU stall.
  if (audio_only) {
    fb::BridgeSessionTelemetry tel{};
    fb::GetSessionTelemetry(tel);
    std::filesystem::path out_dir;
    std::string bm_id;
    if (session_on) {
      diagnostics::SessionBookmarkMeta meta{};
      meta.frame_seq = tel.frame_seq;
      meta.world = tel.world_name;
      meta.car = tel.car_media;
      meta.camera_mode = tel.camera_mode;
      meta.tod_hours = tel.tod_hours;
      std::memcpy(meta.world_pos, tel.world_pos, sizeof(meta.world_pos));
      meta.tags = {"audio"};
      meta.deep = false;
      meta.audio_only = true;
      out_dir = sr::BeginSessionBookmark(meta, &bm_id);
    } else {
      const auto now = std::chrono::system_clock::now();
      bm_id = fmt::format("AUD_{:%Y%m%dT%H%M%S}Z_f{}", std::chrono::floor<std::chrono::seconds>(now),
                          tel.frame_seq);
      out_dir = diagnostics::LogsDir().parent_path() / "bug_reports" / bm_id;
      std::error_code ec;
      std::filesystem::create_directories(out_dir, ec);
    }
    uint32_t nat_n = 0u, xen_n = 0u;
    const bool ok_aud = sr::CapturePairedLast10sAudio(out_dir, &nat_n, &xen_n);
    WriteSidecarSnapshots(out_dir, tel.frame_seq, tel.world_name, tel.car_media, tel.camera_mode,
                          tel.world_pos, nat_n, xen_n, false);
    if (session_on && !out_dir.empty()) {
      sr::QueueTagPopup(out_dir, bm_id, false, true);
    }
    if (post_toast) {
      post_toast(ok_aud ? "AUDIO CLIP SAVED" : "AUDIO CLIP EMPTY", bm_id,
                 fmt::format("Native {} fr | Xenos {} fr", nat_n, xen_n));
    }
    g_capturing = false;
    return;
  }

  if (!presenter) {
    if (post_toast) post_toast("BUG REPORT", "Capture unavailable", "Presenter not ready");
    g_capturing = false;
    return;
  }

  // Hide REC badge before dual capture so it never appears inside native.png.
  sr::SetBadgeHiddenForCapture(true);

  std::string reason;
  if (!fb::BeginDualCapture(&reason)) {
    sr::SetBadgeHiddenForCapture(false);
    if (post_toast) {
      post_toast("BUG REPORT", "Capture unavailable",
                 reason.empty() ? "No active 3D scene" : reason);
    }
    g_capturing = false;
    return;
  }

  fb::DualCaptureMeta meta{};
  const bool ready = fb::WaitForDualCaptureReady(meta, 5000u);
  rex::ui::RawImage sbs;
  bool got_sbs = false;
  if (ready) {
    for (int attempt = 0; attempt < 25; ++attempt) {
      rex::ui::RawImage probe;
      if (presenter->CaptureGuestOutput(probe) && probe.width >= 64u && probe.height >= 64u &&
          (probe.width % 2u) == 0u &&
          (meta.width == 0u || probe.width >= meta.width * 2u - 4u)) {
        sbs = std::move(probe);
        got_sbs = true;
        break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(16));
    }
  }
  fb::EndDualCapture();
  sr::SetBadgeHiddenForCapture(false);

  if (!ready || !got_sbs) {
    REXLOG_WARN("BugReportCapture: lockstep capture timed out (ready={}, got_sbs={})", ready,
                got_sbs);
    if (post_toast) {
      post_toast("BUG REPORT", "Capture failed",
                 ready ? "Could not read lockstep frame" : "Timed out waiting for 3D scene");
    }
    g_capturing = false;
    return;
  }

  const uint32_t single_w = sbs.width / 2u;
  const uint32_t h = sbs.height;
  std::vector<uint8_t> xenos_rgba, native_rgba;
  SliceHalfRgba(sbs, 0u, single_w, xenos_rgba);
  SliceHalfRgba(sbs, single_w, single_w, native_rgba);
  for (uint32_t y = 0u; y < h; ++y) {
    for (uint32_t dx = 0u; dx < 2u; ++dx) {
      const uint32_t cx = (single_w > 0u ? single_w - 1u : 0u) + dx;
      if (cx < sbs.width) {
        uint8_t* px = sbs.data.data() + size_t(y) * sbs.stride + size_t(cx) * 4u;
        px[0] = 242u;
        px[1] = 242u;
        px[2] = 242u;
        px[3] = 255u;
      }
    }
  }

  std::filesystem::path out_dir;
  std::string bm_id;
  if (session_on) {
    diagnostics::SessionBookmarkMeta bmeta{};
    bmeta.frame_seq = meta.frame_seq;
    bmeta.world = meta.world_name;
    bmeta.car = meta.car_media_name;
    bmeta.camera_mode = meta.camera_mode;
    bmeta.tod_hours = meta.time_of_day_sec / 3600.0f;
    std::memcpy(bmeta.world_pos, meta.eye_world, sizeof(bmeta.world_pos));
    bmeta.tags = {"general"};
    bmeta.deep = deep;
    bmeta.audio_only = false;
    out_dir = sr::BeginSessionBookmark(bmeta, &bm_id);
  } else {
    const auto now = std::chrono::system_clock::now();
    bm_id = fmt::format("{:%Y%m%dT%H%M%S}Z_f{}", std::chrono::floor<std::chrono::seconds>(now),
                        meta.frame_seq);
    out_dir = diagnostics::LogsDir().parent_path() / "bug_reports" / bm_id;
    std::error_code ec;
    std::filesystem::create_directories(out_dir, ec);
  }

  // Snap paired 10 s audio immediately alongside the visual pair.
  uint32_t nat_frames = 0u, xen_frames = 0u;
  sr::CapturePairedLast10sAudio(out_dir, &nat_frames, &xen_frames);

  const auto xenos_png = EncodePng(xenos_rgba.data(), single_w, h, single_w * 4u, 4u);
  const auto native_png = EncodePng(native_rgba.data(), single_w, h, single_w * 4u, 4u);
  const auto sbs_png = EncodePng(sbs.data.data(), sbs.width, h, sbs.stride, 4u);

  const bool ok_x = WriteFileBytes(out_dir / "xenos.png", xenos_png);
  const bool ok_n = WriteFileBytes(out_dir / "native.png", native_png);
  const bool ok_s = WriteFileBytes(out_dir / "side_by_side.png", sbs_png);

  // Dump Native frame manifest (plus native_depth.f32 on Deep bookmarks).
  std::string man_err;
  if (!fb::DumpCurrentFrameManifest(out_dir, deep, &man_err) && !man_err.empty()) {
    REXLOG_WARN("BugReportCapture: manifest dump warning: {}", man_err);
  }
  if (deep) {
    // Request a Xenos frame dump if fh1_frame_dump_path was configured at startup.
    const std::string dump_path = rex::cvar::GetFlagByName("fh1_frame_dump_path");
    if (!dump_path.empty()) {
      rex::cvar::SetFlagByName("fh1_frame_dump_frame", "-1");
      WriteText(out_dir / "xenos_frame_request.json",
                fmt::format("{{\"fh1_frame_dump_path\":\"{}\",\"frame_seq\":{}}}\n",
                            JsonEscape(dump_path), meta.frame_seq));
    }
  }

  WriteSidecarSnapshots(out_dir, meta.frame_seq, meta.world_name, meta.car_media_name,
                        meta.camera_mode, meta.eye_world, nat_frames, xen_frames, deep);

  const std::string meta_json = fmt::format(
      "{{\n"
      "  \"schema\": 1,\n"
      "  \"game\": \"fh2\",\n"
      "  \"frame_sequence\": {},\n"
      "  \"deep\": {},\n"
      "  \"prior_renderer\": \"{}\",\n"
      "  \"single_resolution\": [{}, {}],\n"
      "  \"world\": {{\"track_id\": {}, \"name\": \"{}\", \"game_mode\": {}, \"is_paused\": {}, "
      "\"is_showroom\": {}, \"time_of_day_sec\": {:.2f}}},\n"
      "  \"camera\": {{\"mode\": {}, \"eye_world\": [{:.3f}, {:.3f}, {:.3f}]}},\n"
      "  \"player_car\": {{\"car_id\": {}, \"media_name\": \"{}\", \"world_pos\": [{:.3f}, {:.3f}, {:.3f}]}},\n"
      "  \"native_stats\": {{\"device\": \"{}\", \"msaa\": {}, \"gpu_frame_ms\": {:.2f}, "
      "\"resident_draws\": {}, \"draws_drawn\": {}, \"draws_culled\": {}, \"hiz_culled\": {}, "
      "\"shadow_draws\": {}, \"world_chunks\": {}, \"world_tex_count\": {}, \"upload_queue\": {}, "
      "\"loaded_cars\": {}, \"car_procedural_fallbacks\": {}, \"vram_used_mb\": {:.1f}, \"vram_budget_mb\": {:.1f}, "
      "\"adapted_luminance\": {:.4f}}}\n"
      "}}\n",
      meta.frame_seq, deep ? "true" : "false", JsonEscape(meta.prior_renderer), single_w, h,
      meta.track_id, JsonEscape(meta.world_name), meta.game_mode, meta.is_paused ? "true" : "false",
      meta.is_showroom ? "true" : "false", meta.time_of_day_sec, meta.camera_mode,
      meta.eye_world[0], meta.eye_world[1], meta.eye_world[2], meta.car_id,
      JsonEscape(meta.car_media_name), meta.car_world[0], meta.car_world[1], meta.car_world[2],
      JsonEscape(meta.device_name), meta.msaa, meta.gpu_frame_ms, meta.resident_draws,
      meta.draws_drawn, meta.draws_culled, meta.hiz_culled, meta.shadow_draws, meta.world_chunks,
      meta.world_tex_count, meta.upload_queue, meta.loaded_cars, meta.car_procedural_fallbacks,
      double(meta.vram_used_bytes) / (1024.0 * 1024.0),
      double(meta.vram_budget_bytes) / (1024.0 * 1024.0), meta.adapted_luminance);
  WriteText(out_dir / "metadata.json", meta_json);

  if (ok_x && ok_n && ok_s) {
    REXLOG_INFO("Bug report pair saved: {} ({}x{} per renderer, deep={})",
                rex::path_to_utf8(out_dir), single_w, h, deep);
    diagnostics::RecordEvent("bug_report.pair_saved",
                             {{"dir", rex::path_to_utf8(out_dir)},
                              {"width", std::to_string(single_w)},
                              {"height", std::to_string(h)},
                              {"deep", deep ? "1" : "0"},
                              {"frame_seq", std::to_string(meta.frame_seq)}});
    if (session_on && !out_dir.empty()) {
      sr::QueueTagPopup(out_dir, bm_id, deep, false);
    }
    if (post_toast) {
      post_toast(deep ? "DEEP BOOKMARK SAVED" : "BOOKMARK SAVED", bm_id,
                 session_on ? "bookmarks/" + bm_id : "bug_reports/" + bm_id);
    }
  } else {
    REXLOG_ERROR("BugReportCapture: failed writing PNGs under {}", rex::path_to_utf8(out_dir));
    if (post_toast) post_toast("BUG REPORT", "Write failed", bm_id);
  }
  g_capturing = false;
}

}  // namespace

void SaveBugReportPair(rex::ui::Presenter* presenter, BugReportToastFn post_toast) {
  CaptureSessionBookmark(presenter, BookmarkCaptureKind::kQuick, std::move(post_toast));
}

void CaptureSessionBookmark(rex::ui::Presenter* presenter, BookmarkCaptureKind kind,
                            BugReportToastFn post_toast) {
  if (g_capturing.exchange(true)) {
    if (post_toast) post_toast("BUG REPORT", "Capture already in progress", "");
    return;
  }
  std::thread([presenter, kind, post_toast = std::move(post_toast)] {
    RunBookmarkCapture(presenter, kind, std::move(post_toast));
  }).detach();
}

void WaitForBugReportCapture() {
  const auto give_up = std::chrono::steady_clock::now() + std::chrono::seconds(6);
  while (g_capturing && std::chrono::steady_clock::now() < give_up) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
}

}  // namespace lavender_shift::ui
