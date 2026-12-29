#pragma once

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace lavender_shift::diagnostics {

struct SessionStartInfo {
  std::string game = "fh2";
  std::string title = "Forza Horizon 2 (TU2)";
  std::string started_utc;
  std::string world;
  std::string car;
  uint32_t renderer_abi = 28u;
  uint32_t audio_abi = 10u;
  bool paired_audio = true;
};

struct SessionTimelineRow {
  uint64_t frame_seq = 0u;
  std::string world;
  std::string car;
  uint32_t camera_mode = 0u;
  float tod_hours = 0.0f;
  float fps = 0.0f;
  float frame_ms = 0.0f;
  float gpu_ms = 0.0f;
  float vram_mb = 0.0f;
  uint32_t upload_queue = 0u;
  std::string renderer = "native";
  bool gameplay_3d = false;
  bool unexpected_xenos_fallback = false;
  std::string fallback_reason;
  double world_pos[3]{};
};

struct SessionMissingEntry {
  std::string domain = "render";  // "render" or "audio"
  uint32_t category = 0u;
  std::string key;
  std::string detail;
  uint32_t count = 1u;
  uint64_t first_frame = 0u;
  uint64_t last_frame = 0u;
  int32_t car_id = 0;
  float world_pos[3]{};
};

struct SessionAnomalyPacket {
  std::string kind;
  std::string reason;
  uint64_t frame_seq = 0u;
  float frame_ms = 0.0f;
  std::string world;
  uint32_t game_mode = 0u;
  uint32_t count_value = 0u;
};

struct SessionBookmarkMeta {
  std::string id;
  uint64_t frame_seq = 0u;
  std::string world;
  std::string car;
  uint32_t camera_mode = 0u;
  float tod_hours = 0.0f;
  double world_pos[3]{};
  std::vector<std::string> tags;
  std::string note;
  bool deep = false;
  bool audio_only = false;
};

// Pure host-side session writer matching shift-engine/tools/analyze-playtest-session.py
// schema verbatim. Free of runtime/GPU dependencies for standalone CTest verification.
class SessionRecorderCore {
 public:
  static constexpr double kDefaultAnomalyCooldownSec = 15.0;

  explicit SessionRecorderCore(double anomaly_cooldown_sec = kDefaultAnomalyCooldownSec)
      : anomaly_cooldown_sec_(anomaly_cooldown_sec) {}

  bool Start(const std::filesystem::path& session_dir, const SessionStartInfo& info);
  void Stop();
  bool is_active() const noexcept;
  std::filesystem::path session_dir() const;

  void AppendTimelineRow(const SessionTimelineRow& row);
  void AppendMissingEvent(const SessionMissingEntry& entry);

  // Rate-limited to <= 1 emission per anomaly_cooldown_sec per `kind`.
  // When audio buffers are provided, emits an anomaly subdirectory with paired WAVs.
  bool TryRecordAnomaly(const SessionAnomalyPacket& pkt, double now_sec,
                        const float* native_lr = nullptr, uint32_t native_frames = 0u,
                        uint32_t native_sr = 48000u, const float* xenos_lr = nullptr,
                        uint32_t xenos_frames = 0u, uint32_t xenos_sr = 48000u);

  // Creates bookmarks/BM_NNN_<ts>/, writes initial bookmark.json, returns dir path.
  std::filesystem::path CreateBookmark(const SessionBookmarkMeta& meta, std::string* out_id = nullptr);
  static bool UpdateBookmarkTagsAndNote(const std::filesystem::path& bm_dir,
                                        const std::vector<std::string>& tags,
                                        std::string_view note);

  static bool WritePairedAudioWavs(const std::filesystem::path& target_dir,
                                   const float* native_lr, uint32_t native_frames,
                                   uint32_t native_sr, const float* xenos_lr,
                                   uint32_t xenos_frames, uint32_t xenos_sr);

  uint32_t bookmark_count() const noexcept;
  uint64_t missing_event_count() const noexcept;
  uint32_t hitch_count() const noexcept;
  uint32_t anomaly_count() const noexcept;

  static std::string JsonEscape(std::string_view s);
  static std::string UtcTimestampCompact();
  static std::string UtcTimestampIso();

 private:
  static std::string FormatBookmarkJson(const SessionBookmarkMeta& meta);

  double anomaly_cooldown_sec_ = kDefaultAnomalyCooldownSec;
  mutable std::mutex mutex_;
  bool active_ = false;
  std::filesystem::path session_dir_;
  std::ofstream timeline_ofs_;
  std::ofstream missing_ofs_;
  uint32_t bookmark_count_ = 0u;
  uint64_t missing_event_count_ = 0u;
  uint32_t hitch_count_ = 0u;
  uint32_t anomaly_count_ = 0u;
  std::unordered_map<std::string, double> last_anomaly_sec_;
};

}  // namespace lavender_shift::diagnostics
