#include "diagnostics/session_recorder.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

#include <rex/cvar.h>
#include <rex/filesystem.h>
#include <rex/input/input.h>
#include <rex/input/input_system.h>
#include <rex/logging.h>

#include "diagnostics/frame_profiler.h"
#include "guest_native/guest_native.h"
#include "native_audio/forzatech_audio_bridge.h"
#include "native_renderer/forzatech_bridge/forzatech_bridge.h"

REXCVAR_DEFINE_BOOL(lavender_session_record, false, "Diagnostics",
                    "Record a self-serve playtest session (timeline, missing ledger, anomalies, "
                    "paired 10s audio ringbuffer, bookmarks)")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_STRING(lavender_session_dir, "", "Diagnostics",
                      "Output directory for playtest session recording (defaults to "
                      "<user_root>/sessions/fh2_<timestamp>)")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_BOOL(lavender_session_headless, false, "Diagnostics",
                    "Skip the ImGui quick-tag popup after bookmarks during scripted runs")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);

namespace lavender_shift::diagnostics::session_recorder {
namespace {

constexpr uint32_t kAudioRingMaxFrames = 48000u * 10u;

class SessionRecorderRuntime {
 public:
  void Install(const std::filesystem::path& user_root, rex::input::InputSystem* input_system,
               TriggerBookmarkFn trigger_fn) {
    Uninstall();
    {
      std::lock_guard<std::mutex> lock(mutex_);
      user_root_ = user_root;
      input_system_ = input_system;
      trigger_fn_ = std::move(trigger_fn);
      stop_requested_ = false;
    }
    rex::cvar::RegisterChangeCallback(
        "lavender_session_record", [this](std::string_view, std::string_view) {
          if (REXCVAR_GET(lavender_session_record)) {
            if (!core_.is_active()) Start({});
          } else {
            if (core_.is_active()) Stop();
          }
        });
    if (REXCVAR_GET(lavender_session_record)) {
      Start({});
    }
    poll_thread_ = std::thread([this] { PollLoop(); });
  }

  void Uninstall() {
    rex::cvar::UnregisterChangeCallbacks("lavender_session_record");
    {
      std::lock_guard<std::mutex> lock(mutex_);
      stop_requested_ = true;
    }
    poll_cv_.notify_all();
    if (poll_thread_.joinable()) poll_thread_.join();
    Stop();
    std::lock_guard<std::mutex> lock(mutex_);
    input_system_ = nullptr;
    trigger_fn_ = {};
  }

  bool Start(const std::filesystem::path& optional_dir) {
    if (core_.is_active()) return true;
    std::filesystem::path dir = optional_dir;
    if (dir.empty()) {
      const std::string cvar_dir = REXCVAR_GET(lavender_session_dir);
      if (!cvar_dir.empty()) {
        dir = std::filesystem::path(cvar_dir);
      } else {
        std::lock_guard<std::mutex> lock(mutex_);
        dir = user_root_ / "sessions" / ("fh2_" + SessionRecorderCore::UtcTimestampCompact());
      }
    }

    namespace fb = lavender_shift::native_renderer::forzatech_bridge;
    namespace fa = lavender_shift::native_audio::forzatech_audio_bridge;
    fb::BridgeSessionTelemetry tel{};
    fb::GetSessionTelemetry(tel);

    SessionStartInfo info{};
    info.game = "fh2";
    info.title = "Forza Horizon 2 (TU2)";
    info.started_utc = SessionRecorderCore::UtcTimestampIso();
    info.world = tel.world_name;
    info.car = tel.car_media;
    info.renderer_abi = 28u;
    info.audio_abi = 10u;
    info.paired_audio = true;

    if (!core_.Start(dir, info)) {
      REXLOG_ERROR("SessionRecorder: failed to start recording under {}", rex::path_to_utf8(dir));
      return false;
    }

    {
      std::lock_guard<std::mutex> lock(mutex_);
      start_tp_ = std::chrono::steady_clock::now();
      last_timeline_sec_ = -1.0;
      prev_world_ = tel.world_name;
      prev_car_ = tel.car_media;
      prev_camera_ = tel.camera_mode;
      prev_native_active_ = tel.native_active;
      prev_unexpected_fallback_ = tel.unexpected_xenos_fallback;
      prev_car_fallbacks_ = tel.car_procedural_fallbacks;
      prev_audio_stalls_ = 0u;
      prev_audio_underruns_ = 0u;
    }

    // Automatically arm paired 10 s audio capture (Native + guest Xenos FMOD ringbuffer)
    // and enable shadow diagnostics while session recording is active.
    guest_native::ResetXenosAudioRing();
    guest_native::SetXenosAudioRingEnabled(true);
    if (rex::cvar::GetFlagByName("lavender_native_audio_shadow") != "true") {
      rex::cvar::SetFlagByName("lavender_native_audio_shadow", "true");
    }
    fb::SetSessionRecording(true);
    fa::SetSessionRecording(true);
    REXCVAR_SET(lavender_session_record, true);
    REXLOG_INFO("SessionRecorder: started recording -> {}", rex::path_to_utf8(dir));
    return true;
  }

  void Stop() {
    namespace fb = lavender_shift::native_renderer::forzatech_bridge;
    namespace fa = lavender_shift::native_audio::forzatech_audio_bridge;
    const bool was_active = core_.is_active();
    if (was_active) {
      DrainMissing();
      core_.Stop();
    }
    fb::SetSessionRecording(false);
    fa::SetSessionRecording(false);
    guest_native::SetXenosAudioRingEnabled(false);
    if (was_active) {
      REXLOG_INFO("SessionRecorder: stopped (dir={}, bookmarks={}, missing={}, hitches={})",
                  rex::path_to_utf8(core_.session_dir()), core_.bookmark_count(),
                  core_.missing_event_count(), core_.hitch_count());
    }
  }

  bool IsRecording() const noexcept { return core_.is_active(); }
  std::filesystem::path ActiveDir() const { return core_.session_dir(); }

  void SetBadgeHidden(bool hidden) noexcept {
    badge_hidden_.store(hidden, std::memory_order_release);
  }

  void GetBadge(SessionBadgeSnapshot& out) const {
    out = {};
    out.recording = core_.is_active();
    out.headless = REXCVAR_GET(lavender_session_headless);
    out.capture_hidden = badge_hidden_.load(std::memory_order_acquire);
    out.bookmark_count = core_.bookmark_count();
    out.missing_count = core_.missing_event_count();
    out.hitch_count = core_.hitch_count();
    out.anomaly_count = core_.anomaly_count();
    if (out.recording) {
      std::lock_guard<std::mutex> lock(mutex_);
      out.elapsed_sec =
          std::chrono::duration<double>(std::chrono::steady_clock::now() - start_tp_).count();
    }
  }

  std::filesystem::path BeginBookmark(const SessionBookmarkMeta& meta, std::string* out_id) {
    return core_.CreateBookmark(meta, out_id);
  }

  void QueuePopup(const std::filesystem::path& bm_dir, const std::string& bm_id, bool deep,
                  bool audio_only) {
    if (REXCVAR_GET(lavender_session_headless)) return;
    std::lock_guard<std::mutex> lock(popup_mutex_);
    pending_popup_ = PendingTagPopup{bm_dir, bm_id, deep, audio_only};
    has_popup_ = true;
  }

  bool TakePopup(PendingTagPopup& out) {
    std::lock_guard<std::mutex> lock(popup_mutex_);
    if (!has_popup_) return false;
    out = std::move(pending_popup_);
    pending_popup_ = {};
    has_popup_ = false;
    return true;
  }

  bool PollPadButtons(uint16_t& out_buttons) const {
    out_buttons = 0u;
    rex::input::InputSystem* is = nullptr;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      is = input_system_;
    }
    if (!is) return false;
    rex::input::X_INPUT_STATE st{};
    if (is->GetHostPadState(0u, &st) != 0u) return false;
    out_buttons = static_cast<uint16_t>(st.gamepad.buttons);
    return true;
  }

 private:
  void DrainMissing() {
    namespace fb = lavender_shift::native_renderer::forzatech_bridge;
    namespace fa = lavender_shift::native_audio::forzatech_audio_bridge;

    fb::MissingEventRecord rev[64]{};
    for (int iter = 0; iter < 8; ++iter) {
      const uint32_t n = fb::DrainMissingRenderEvents(rev, 64u);
      for (uint32_t i = 0u; i < n; ++i) {
        SessionMissingEntry e{};
        e.domain = "render";
        e.category = rev[i].category;
        e.key = rev[i].key;
        e.detail = rev[i].detail;
        e.count = std::max<uint32_t>(1u, rev[i].count);
        e.first_frame = rev[i].first_frame;
        e.last_frame = rev[i].last_frame;
        e.car_id = rev[i].car_id;
        std::memcpy(e.world_pos, rev[i].world_pos, sizeof(e.world_pos));
        core_.AppendMissingEvent(e);
      }
      if (n < 64u) break;
    }

    fa::AudioMissingEventRecord aev[64]{};
    for (int iter = 0; iter < 8; ++iter) {
      const uint32_t n = fa::DrainMissingAudioEvents(aev, 64u);
      for (uint32_t i = 0u; i < n; ++i) {
        SessionMissingEntry e{};
        e.domain = "audio";
        e.category = aev[i].category;
        e.key = aev[i].key;
        e.detail = aev[i].detail;
        e.count = std::max<uint32_t>(1u, aev[i].count);
        e.first_frame = aev[i].first_frame;
        e.last_frame = aev[i].last_frame;
        e.car_id = aev[i].car_id;
        std::memcpy(e.world_pos, aev[i].world_pos, sizeof(e.world_pos));
        core_.AppendMissingEvent(e);
      }
      if (n < 64u) break;
    }
  }

  void PollPadChords() {
    uint16_t btns = 0u;
    if (!PollPadButtons(btns)) {
      prev_chord_btns_ = 0u;
      return;
    }
    const bool back = (btns & rex::input::X_INPUT_GAMEPAD_BACK) != 0u;
    const uint16_t prev = prev_chord_btns_;
    prev_chord_btns_ = btns;
    if (!back) return;

    const bool rb_edge = (btns & rex::input::X_INPUT_GAMEPAD_RIGHT_SHOULDER) != 0u &&
                         (prev & rex::input::X_INPUT_GAMEPAD_RIGHT_SHOULDER) == 0u;
    const bool lb_edge = (btns & rex::input::X_INPUT_GAMEPAD_LEFT_SHOULDER) != 0u &&
                         (prev & rex::input::X_INPUT_GAMEPAD_LEFT_SHOULDER) == 0u;
    const bool x_edge = (btns & rex::input::X_INPUT_GAMEPAD_X) != 0u &&
                        (prev & rex::input::X_INPUT_GAMEPAD_X) == 0u;
    if (!rb_edge && !lb_edge && !x_edge) return;

    TriggerBookmarkFn fn;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      fn = trigger_fn_;
    }
    if (!fn) return;
    if (rb_edge) fn(BookmarkTriggerKind::kQuick);
    else if (lb_edge) fn(BookmarkTriggerKind::kDeep);
    else if (x_edge) fn(BookmarkTriggerKind::kAudioOnly);
  }

  void PollSessionTick() {
    if (!core_.is_active()) return;
    DrainMissing();

    namespace fb = lavender_shift::native_renderer::forzatech_bridge;
    namespace fa = lavender_shift::native_audio::forzatech_audio_bridge;
    fb::BridgeSessionTelemetry tel{};
    fb::GetSessionTelemetry(tel);
    ProfilerUiSnapshot prof{};
    GetProfilerUiSnapshot(prof);
    fa::AudioSessionState aud{};
    fa::GetAudioSessionState(aud);

    const double now_s =
        std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    const float frame_ms = prof.has_frame ? prof.latest.frame_ms : 0.0f;
    const float fps = (frame_ms > 0.1f) ? (1000.0f / frame_ms) : 0.0f;

    bool emit_timeline = false;
    bool car_fb_increased = false;
    bool audio_stalled = false;
    uint32_t stall_delta = 0u;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      const bool state_changed = (prev_world_ != tel.world_name) || (prev_car_ != tel.car_media) ||
                                 (prev_camera_ != tel.camera_mode) ||
                                 (prev_native_active_ != tel.native_active) ||
                                 (prev_unexpected_fallback_ != tel.unexpected_xenos_fallback);
      if (state_changed || last_timeline_sec_ < 0.0 || (now_s - last_timeline_sec_) >= 1.0) {
        emit_timeline = true;
        last_timeline_sec_ = now_s;
        prev_world_ = tel.world_name;
        prev_car_ = tel.car_media;
        prev_camera_ = tel.camera_mode;
        prev_native_active_ = tel.native_active;
        prev_unexpected_fallback_ = tel.unexpected_xenos_fallback;
      }
      if (tel.car_procedural_fallbacks > prev_car_fallbacks_) {
        car_fb_increased = true;
        prev_car_fallbacks_ = tel.car_procedural_fallbacks;
      }
      if (aud.stalls > prev_audio_stalls_ || aud.underruns > prev_audio_underruns_) {
        audio_stalled = true;
        stall_delta = uint32_t((aud.stalls - prev_audio_stalls_) +
                               (aud.underruns - prev_audio_underruns_));
        prev_audio_stalls_ = aud.stalls;
        prev_audio_underruns_ = aud.underruns;
      }
    }

    if (emit_timeline) {
      SessionTimelineRow row{};
      row.frame_seq = tel.frame_seq > 0u ? tel.frame_seq : (prof.has_frame ? prof.latest.frame_seq : 0u);
      row.world = tel.world_name;
      row.car = tel.car_media;
      row.camera_mode = tel.camera_mode;
      row.tod_hours = tel.tod_hours;
      row.fps = fps;
      row.frame_ms = frame_ms;
      row.gpu_ms = prof.has_frame ? prof.latest.total_gpu_ms : tel.gpu_frame_ms;
      row.vram_mb = float(double(tel.vram_used_bytes) / (1024.0 * 1024.0));
      row.upload_queue = tel.upload_queue;
      row.renderer = tel.native_active ? "native" : "xenos";
      row.gameplay_3d = tel.valid_3d;
      row.unexpected_xenos_fallback = tel.unexpected_xenos_fallback;
      row.fallback_reason = tel.fallback_reason;
      std::memcpy(row.world_pos, tel.world_pos, sizeof(row.world_pos));
      core_.AppendTimelineRow(row);
    }

    if (frame_ms > 50.0f) {
      SessionAnomalyPacket p{};
      p.kind = "frame_hitch";
      p.reason = "frame_ms_gt_50";
      p.frame_seq = tel.frame_seq;
      p.frame_ms = frame_ms;
      p.world = tel.world_name;
      p.game_mode = tel.game_mode;
      core_.TryRecordAnomaly(p, now_s);
    }
    if (car_fb_increased) {
      SessionAnomalyPacket p{};
      p.kind = "car_procedural_fallback";
      p.reason = "car_procedural_fallbacks_increased";
      p.frame_seq = tel.frame_seq;
      p.world = tel.world_name;
      p.game_mode = tel.game_mode;
      p.count_value = tel.car_procedural_fallbacks;
      core_.TryRecordAnomaly(p, now_s);
    }
    if (tel.unexpected_xenos_fallback) {
      SessionAnomalyPacket p{};
      p.kind = "unexpected_xenos_fallback";
      p.reason = tel.fallback_reason[0] ? tel.fallback_reason : "unexpected_xenos_fallback";
      p.frame_seq = tel.frame_seq;
      p.world = tel.world_name;
      p.game_mode = tel.game_mode;
      core_.TryRecordAnomaly(p, now_s);
    }
    if (audio_stalled) {
      std::vector<float> nat_pcm(size_t(kAudioRingMaxFrames) * 2u);
      std::vector<float> xen_pcm(size_t(kAudioRingMaxFrames) * 2u);
      uint32_t nat_sr = 48000u, xen_sr = 48000u;
      const uint32_t nat_n = fa::CopyRecentNativePcm(nat_pcm.data(), kAudioRingMaxFrames, &nat_sr);
      const uint32_t xen_n =
          guest_native::CopyRecentXenosPcm(xen_pcm.data(), kAudioRingMaxFrames, &xen_sr);
      SessionAnomalyPacket p{};
      p.kind = "audio_stall";
      p.reason = "native_audio_stall_or_underrun";
      p.frame_seq = tel.frame_seq;
      p.world = tel.world_name;
      p.game_mode = tel.game_mode;
      p.count_value = stall_delta;
      core_.TryRecordAnomaly(p, now_s, nat_pcm.data(), nat_n, nat_sr, xen_pcm.data(), xen_n,
                             xen_sr);
    }
  }

  void PollLoop() {
    while (true) {
      std::unique_lock<std::mutex> lock(mutex_);
      poll_cv_.wait_for(lock, std::chrono::milliseconds(100), [this] { return stop_requested_; });
      if (stop_requested_) break;
      lock.unlock();
      PollPadChords();
      PollSessionTick();
    }
  }

  SessionRecorderCore core_{SessionRecorderCore::kDefaultAnomalyCooldownSec};
  mutable std::mutex mutex_;
  std::condition_variable poll_cv_;
  std::thread poll_thread_;
  bool stop_requested_ = false;
  std::filesystem::path user_root_;
  rex::input::InputSystem* input_system_ = nullptr;
  TriggerBookmarkFn trigger_fn_;
  std::chrono::steady_clock::time_point start_tp_{};
  double last_timeline_sec_ = -1.0;
  std::string prev_world_;
  std::string prev_car_;
  uint32_t prev_camera_ = 0u;
  bool prev_native_active_ = false;
  bool prev_unexpected_fallback_ = false;
  uint32_t prev_car_fallbacks_ = 0u;
  uint64_t prev_audio_stalls_ = 0u;
  uint64_t prev_audio_underruns_ = 0u;
  uint16_t prev_chord_btns_ = 0u;
  std::atomic<bool> badge_hidden_{false};

  std::mutex popup_mutex_;
  PendingTagPopup pending_popup_{};
  bool has_popup_ = false;
};

SessionRecorderRuntime& Runtime() {
  static SessionRecorderRuntime r;
  return r;
}

}  // namespace

void InstallSessionRecorder(const std::filesystem::path& user_root,
                            rex::input::InputSystem* input_system,
                            TriggerBookmarkFn trigger_fn) {
  Runtime().Install(user_root, input_system, std::move(trigger_fn));
}

void UninstallSessionRecorder() { Runtime().Uninstall(); }
bool StartRecording(const std::filesystem::path& optional_dir) {
  return Runtime().Start(optional_dir);
}
void StopRecording() { Runtime().Stop(); }
bool IsRecording() { return Runtime().IsRecording(); }
bool IsHeadless() { return REXCVAR_GET(lavender_session_headless); }
std::filesystem::path ActiveSessionDir() { return Runtime().ActiveDir(); }
void SetBadgeHiddenForCapture(bool hidden) { Runtime().SetBadgeHidden(hidden); }
void GetBadgeSnapshot(SessionBadgeSnapshot& out) { Runtime().GetBadge(out); }

std::filesystem::path BeginSessionBookmark(const SessionBookmarkMeta& meta, std::string* out_id) {
  return Runtime().BeginBookmark(meta, out_id);
}

bool CapturePairedLast10sAudio(const std::filesystem::path& bm_dir, uint32_t* out_native_frames,
                               uint32_t* out_xenos_frames) {
  namespace fa = lavender_shift::native_audio::forzatech_audio_bridge;
  std::vector<float> nat_pcm(size_t(kAudioRingMaxFrames) * 2u);
  std::vector<float> xen_pcm(size_t(kAudioRingMaxFrames) * 2u);
  uint32_t nat_sr = 48000u;
  uint32_t xen_sr = 48000u;
  const uint32_t nat_n = fa::CopyRecentNativePcm(nat_pcm.data(), kAudioRingMaxFrames, &nat_sr);
  const uint32_t xen_n =
      guest_native::CopyRecentXenosPcm(xen_pcm.data(), kAudioRingMaxFrames, &xen_sr);
  if (out_native_frames) *out_native_frames = nat_n;
  if (out_xenos_frames) *out_xenos_frames = xen_n;
  return SessionRecorderCore::WritePairedAudioWavs(bm_dir, nat_pcm.data(), nat_n, nat_sr,
                                                   xen_pcm.data(), xen_n, xen_sr);
}

void QueueTagPopup(const std::filesystem::path& bm_dir, const std::string& bm_id, bool deep,
                   bool audio_only) {
  Runtime().QueuePopup(bm_dir, bm_id, deep, audio_only);
}

bool TakePendingTagPopup(PendingTagPopup& out) { return Runtime().TakePopup(out); }

bool PollPadButtonsForUi(uint16_t& out_buttons) { return Runtime().PollPadButtons(out_buttons); }

}  // namespace lavender_shift::diagnostics::session_recorder
