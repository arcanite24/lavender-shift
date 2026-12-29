#include "diagnostics/session_recorder_core.h"

#include <chrono>
#include <cstdio>
#include <ctime>
#include <iomanip>
#include <sstream>

#include "diagnostics/stereo_ring_buffer.h"

namespace lavender_shift::diagnostics {
namespace {

std::tm UtcNowTm() {
  const auto now = std::chrono::system_clock::now();
  const std::time_t tt = std::chrono::system_clock::to_time_t(now);
  std::tm out{};
#if defined(_WIN32)
  gmtime_s(&out, &tt);
#else
  gmtime_r(&tt, &out);
#endif
  return out;
}

std::string FormatFloat(double v, int prec) {
  char buf[64]{};
  std::snprintf(buf, sizeof(buf), "%.*f", prec, v);
  return buf;
}

bool WriteTextFile(const std::filesystem::path& path, const std::string& content) {
  std::error_code ec;
  if (path.has_parent_path()) std::filesystem::create_directories(path.parent_path(), ec);
  std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
  if (!ofs.is_open()) return false;
  ofs.write(content.data(), std::streamsize(content.size()));
  ofs.flush();
  return bool(ofs);
}

std::string ReadWholeTextFile(const std::filesystem::path& path) {
  std::ifstream ifs(path, std::ios::binary);
  if (!ifs.is_open()) return {};
  std::ostringstream oss;
  oss << ifs.rdbuf();
  return oss.str();
}

std::string FormatStringArray(const std::vector<std::string>& items) {
  std::string out = "[";
  for (size_t i = 0; i < items.size(); ++i) {
    if (i > 0) out += ", ";
    out.push_back('"');
    out += SessionRecorderCore::JsonEscape(items[i]);
    out.push_back('"');
  }
  out.push_back(']');
  return out;
}

}  // namespace

std::string SessionRecorderCore::JsonEscape(std::string_view s) {
  std::string out;
  out.reserve(s.size() + 8u);
  for (char c : s) {
    if (c == '\\') {
      out += "\\\\";
    } else if (c == '"') {
      out += "\\\"";
    } else if (c == '\n') {
      out += "\\n";
    } else if (c == '\r') {
      out += "\\r";
    } else if (c == '\t') {
      out += "\\t";
    } else if (static_cast<unsigned char>(c) >= 0x20u) {
      out.push_back(c);
    }
  }
  return out;
}

std::string SessionRecorderCore::UtcTimestampCompact() {
  const std::tm tm = UtcNowTm();
  char buf[32]{};
  std::snprintf(buf, sizeof(buf), "%04d%02d%02dT%02d%02d%02dZ", tm.tm_year + 1900, tm.tm_mon + 1,
                tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec);
  return buf;
}

std::string SessionRecorderCore::UtcTimestampIso() {
  const std::tm tm = UtcNowTm();
  char buf[32]{};
  std::snprintf(buf, sizeof(buf), "%04d-%02d-%02dT%02d:%02d:%02dZ", tm.tm_year + 1900,
                tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec);
  return buf;
}

bool SessionRecorderCore::Start(const std::filesystem::path& session_dir,
                                const SessionStartInfo& info) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (timeline_ofs_.is_open()) timeline_ofs_.close();
  if (missing_ofs_.is_open()) missing_ofs_.close();

  std::error_code ec;
  std::filesystem::create_directories(session_dir / "bookmarks", ec);
  std::filesystem::create_directories(session_dir / "anomalies", ec);
  if (ec) return false;

  const std::string started = info.started_utc.empty() ? UtcTimestampIso() : info.started_utc;
  std::ostringstream man;
  man << "{\n"
      << "  \"game\": \"" << JsonEscape(info.game) << "\",\n"
      << "  \"title\": \"" << JsonEscape(info.title) << "\",\n"
      << "  \"started_utc\": \"" << JsonEscape(started) << "\",\n"
      << "  \"world\": \"" << JsonEscape(info.world) << "\",\n"
      << "  \"car\": \"" << JsonEscape(info.car) << "\",\n"
      << "  \"renderer_abi\": " << info.renderer_abi << ",\n"
      << "  \"audio_abi\": " << info.audio_abi << ",\n"
      << "  \"paired_audio\": " << (info.paired_audio ? "true" : "false") << "\n"
      << "}\n";
  if (!WriteTextFile(session_dir / "session_manifest.json", man.str())) return false;

  timeline_ofs_.open(session_dir / "timeline.jsonl", std::ios::binary | std::ios::app);
  missing_ofs_.open(session_dir / "missing_ledger.jsonl", std::ios::binary | std::ios::app);
  if (!timeline_ofs_.is_open() || !missing_ofs_.is_open()) {
    timeline_ofs_.close();
    missing_ofs_.close();
    return false;
  }

  session_dir_ = session_dir;
  bookmark_count_ = 0u;
  missing_event_count_ = 0u;
  hitch_count_ = 0u;
  anomaly_count_ = 0u;
  last_anomaly_sec_.clear();
  active_ = true;
  return true;
}

void SessionRecorderCore::Stop() {
  std::lock_guard<std::mutex> lock(mutex_);
  active_ = false;
  if (timeline_ofs_.is_open()) {
    timeline_ofs_.flush();
    timeline_ofs_.close();
  }
  if (missing_ofs_.is_open()) {
    missing_ofs_.flush();
    missing_ofs_.close();
  }
}

bool SessionRecorderCore::is_active() const noexcept {
  std::lock_guard<std::mutex> lock(mutex_);
  return active_;
}

std::filesystem::path SessionRecorderCore::session_dir() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return session_dir_;
}

void SessionRecorderCore::AppendTimelineRow(const SessionTimelineRow& row) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!active_ || !timeline_ofs_.is_open()) return;
  if (row.frame_ms >= 50.0f) ++hitch_count_;
  timeline_ofs_ << "{"
                << "\"frame_seq\":" << row.frame_seq << ","
                << "\"world\":\"" << JsonEscape(row.world) << "\","
                << "\"car\":\"" << JsonEscape(row.car) << "\","
                << "\"camera_mode\":" << row.camera_mode << ","
                << "\"tod_hours\":" << FormatFloat(row.tod_hours, 3) << ","
                << "\"fps\":" << FormatFloat(row.fps, 2) << ","
                << "\"frame_ms\":" << FormatFloat(row.frame_ms, 2) << ","
                << "\"gpu_ms\":" << FormatFloat(row.gpu_ms, 2) << ","
                << "\"vram_mb\":" << FormatFloat(row.vram_mb, 1) << ","
                << "\"upload_queue\":" << row.upload_queue << ","
                << "\"renderer\":\"" << JsonEscape(row.renderer) << "\","
                << "\"gameplay_3d\":" << (row.gameplay_3d ? "true" : "false") << ","
                << "\"unexpected_xenos_fallback\":"
                << (row.unexpected_xenos_fallback ? "true" : "false") << ","
                << "\"fallback_reason\":\"" << JsonEscape(row.fallback_reason) << "\","
                << "\"world_pos\":[" << FormatFloat(row.world_pos[0], 3) << ","
                << FormatFloat(row.world_pos[1], 3) << ","
                << FormatFloat(row.world_pos[2], 3) << "]}\n";
  timeline_ofs_.flush();
}

void SessionRecorderCore::AppendMissingEvent(const SessionMissingEntry& entry) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!active_ || !missing_ofs_.is_open()) return;
  ++missing_event_count_;
  missing_ofs_ << "{"
               << "\"domain\":\"" << JsonEscape(entry.domain) << "\","
               << "\"category\":" << entry.category << ","
               << "\"key\":\"" << JsonEscape(entry.key) << "\","
               << "\"detail\":\"" << JsonEscape(entry.detail) << "\","
               << "\"count\":" << entry.count << ","
               << "\"first_frame\":" << entry.first_frame << ","
               << "\"last_frame\":" << entry.last_frame << ","
               << "\"car_id\":" << entry.car_id << ","
               << "\"world_pos\":[" << FormatFloat(entry.world_pos[0], 3) << ","
               << FormatFloat(entry.world_pos[1], 3) << ","
               << FormatFloat(entry.world_pos[2], 3) << "]}\n";
  missing_ofs_.flush();
}

bool SessionRecorderCore::TryRecordAnomaly(const SessionAnomalyPacket& pkt, double now_sec,
                                           const float* native_lr, uint32_t native_frames,
                                           uint32_t native_sr, const float* xenos_lr,
                                           uint32_t xenos_frames, uint32_t xenos_sr) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!active_) return false;
  const std::string kind = pkt.kind.empty() ? "anomaly" : pkt.kind;
  auto it = last_anomaly_sec_.find(kind);
  if (it != last_anomaly_sec_.end() && (now_sec - it->second) < anomaly_cooldown_sec_) {
    return false;
  }
  last_anomaly_sec_[kind] = now_sec;
  const uint32_t idx = ++anomaly_count_;
  if (kind == "frame_hitch") ++hitch_count_;

  std::ostringstream json;
  json << "{\n"
       << "  \"kind\": \"" << JsonEscape(kind) << "\",\n"
       << "  \"reason\": \"" << JsonEscape(pkt.reason) << "\",\n"
       << "  \"frame_seq\": " << pkt.frame_seq << ",\n"
       << "  \"frame_ms\": " << FormatFloat(pkt.frame_ms, 2) << ",\n"
       << "  \"world\": \"" << JsonEscape(pkt.world) << "\",\n"
       << "  \"game_mode\": " << pkt.game_mode << ",\n"
       << "  \"count_value\": " << pkt.count_value << ",\n"
       << "  \"timestamp_utc\": \"" << UtcTimestampIso() << "\"\n"
       << "}\n";

  char stem[128]{};
  std::snprintf(stem, sizeof(stem), "%s_%03u_f%llu", kind.c_str(), idx,
                static_cast<unsigned long long>(pkt.frame_seq));
  const bool has_audio = (native_lr && native_frames > 0u) || (xenos_lr && xenos_frames > 0u);
  if (has_audio) {
    const auto adir = session_dir_ / "anomalies" / stem;
    std::error_code ec;
    std::filesystem::create_directories(adir, ec);
    WriteTextFile(adir / "anomaly.json", json.str());
    WritePairedAudioWavs(adir, native_lr, native_frames, native_sr, xenos_lr, xenos_frames,
                         xenos_sr);
    return true;
  }
  return WriteTextFile(session_dir_ / "anomalies" / (std::string(stem) + ".json"), json.str());
}

std::string SessionRecorderCore::FormatBookmarkJson(const SessionBookmarkMeta& meta) {
  std::ostringstream out;
  out << "{\n"
      << "  \"id\": \"" << JsonEscape(meta.id) << "\",\n"
      << "  \"frame_seq\": " << meta.frame_seq << ",\n"
      << "  \"world\": \"" << JsonEscape(meta.world) << "\",\n"
      << "  \"car\": \"" << JsonEscape(meta.car) << "\",\n"
      << "  \"camera_mode\": " << meta.camera_mode << ",\n"
      << "  \"tod_hours\": " << FormatFloat(meta.tod_hours, 3) << ",\n"
      << "  \"world_pos\": [" << FormatFloat(meta.world_pos[0], 3) << ", "
      << FormatFloat(meta.world_pos[1], 3) << ", " << FormatFloat(meta.world_pos[2], 3) << "],\n"
      << "  \"tags\": " << FormatStringArray(meta.tags) << ",\n"
      << "  \"note\": \"" << JsonEscape(meta.note) << "\",\n"
      << "  \"deep\": " << (meta.deep ? "true" : "false") << ",\n"
      << "  \"audio_only\": " << (meta.audio_only ? "true" : "false") << "\n"
      << "}\n";
  return out.str();
}

std::filesystem::path SessionRecorderCore::CreateBookmark(const SessionBookmarkMeta& meta,
                                                          std::string* out_id) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!active_) return {};
  const uint32_t idx = ++bookmark_count_;
  char id_buf[96]{};
  if (meta.id.empty()) {
    std::snprintf(id_buf, sizeof(id_buf), "BM_%03u_%s", idx, UtcTimestampCompact().c_str());
  } else {
    std::snprintf(id_buf, sizeof(id_buf), "%s", meta.id.c_str());
  }
  SessionBookmarkMeta m = meta;
  m.id = id_buf;
  if (out_id) *out_id = m.id;
  const auto bm_dir = session_dir_ / "bookmarks" / m.id;
  std::error_code ec;
  std::filesystem::create_directories(bm_dir, ec);
  WriteTextFile(bm_dir / "bookmark.json", FormatBookmarkJson(m));
  return bm_dir;
}

bool SessionRecorderCore::UpdateBookmarkTagsAndNote(const std::filesystem::path& bm_dir,
                                                    const std::vector<std::string>& tags,
                                                    std::string_view note) {
  const auto path = bm_dir / "bookmark.json";
  std::string text = ReadWholeTextFile(path);
  if (text.empty()) return false;

  const std::string new_tags = "\"tags\": " + FormatStringArray(tags);
  const std::string new_note = "\"note\": \"" + JsonEscape(note) + "\"";

  auto replace_field = [&](std::string_view prefix, const std::string& replacement) {
    const size_t pos = text.find(prefix);
    if (pos == std::string::npos) return false;
    const size_t end_nl = text.find('\n', pos);
    const size_t end_comma = (end_nl == std::string::npos) ? text.size() : end_nl;
    const bool has_comma = (end_comma > pos && text[end_comma - 1] == ',');
    text.replace(pos, end_comma - pos, replacement + (has_comma ? "," : ""));
    return true;
  };
  const bool ok_t = replace_field("\"tags\":", new_tags);
  const bool ok_n = replace_field("\"note\":", new_note);
  if (!ok_t || !ok_n) return false;
  return WriteTextFile(path, text);
}

bool SessionRecorderCore::WritePairedAudioWavs(const std::filesystem::path& target_dir,
                                               const float* native_lr, uint32_t native_frames,
                                               uint32_t native_sr, const float* xenos_lr,
                                               uint32_t xenos_frames, uint32_t xenos_sr) {
  bool ok = false;
  if (native_lr && native_frames > 0u) {
    ok = WritePcm16StereoWav(target_dir / "audio_last10s_native.wav", native_lr, native_frames,
                             native_sr) ||
         ok;
  }
  if (xenos_lr && xenos_frames > 0u) {
    ok = WritePcm16StereoWav(target_dir / "audio_last10s_xenos.wav", xenos_lr, xenos_frames,
                             xenos_sr) ||
         ok;
  }
  return ok;
}

uint32_t SessionRecorderCore::bookmark_count() const noexcept {
  std::lock_guard<std::mutex> lock(mutex_);
  return bookmark_count_;
}

uint64_t SessionRecorderCore::missing_event_count() const noexcept {
  std::lock_guard<std::mutex> lock(mutex_);
  return missing_event_count_;
}

uint32_t SessionRecorderCore::hitch_count() const noexcept {
  std::lock_guard<std::mutex> lock(mutex_);
  return hitch_count_;
}

uint32_t SessionRecorderCore::anomaly_count() const noexcept {
  std::lock_guard<std::mutex> lock(mutex_);
  return anomaly_count_;
}

}  // namespace lavender_shift::diagnostics
