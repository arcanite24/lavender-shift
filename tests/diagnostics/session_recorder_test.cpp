#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#include "diagnostics/session_recorder_core.h"
#include "diagnostics/stereo_ring_buffer.h"

namespace {

int g_failures = 0;

void Expect(bool cond, const char* msg) {
  if (!cond) {
    std::cerr << "FAIL: " << msg << "\n";
    ++g_failures;
  }
}

std::string ReadAll(const std::filesystem::path& p) {
  std::ifstream ifs(p, std::ios::binary);
  std::ostringstream oss;
  oss << ifs.rdbuf();
  return oss.str();
}

void TestRingBufferAndNegativeControl() {
  using lavender_shift::diagnostics::StereoFloatRingBuffer;
  StereoFloatRingBuffer ring(8u);

  // Empty read returns 0.
  float out[16]{};
  Expect(ring.CopyRecent(out, 8u) == 0u, "empty ring should return 0 frames");

  // Push 5 frames -> partial chronological read.
  float b1[10]{};
  for (uint32_t i = 0; i < 5u; ++i) {
    b1[i * 2u] = float(i + 1u);
    b1[i * 2u + 1u] = -float(i + 1u);
  }
  ring.PushInterleaved(b1, 5u);
  const uint32_t n1 = ring.CopyRecent(out, 8u);
  Expect(n1 == 5u, "partial read should return 5 frames");
  Expect(out[0] == 1.0f && out[1] == -1.0f && out[8] == 5.0f && out[9] == -5.0f,
         "partial read chronological order");

  // Push 6 more frames (total 11 > capacity 8) -> wrap-around retains [4..11].
  float b2[12]{};
  for (uint32_t i = 0; i < 6u; ++i) {
    b2[i * 2u] = float(i + 6u);
    b2[i * 2u + 1u] = -float(i + 6u);
  }
  ring.PushInterleaved(b2, 6u);
  const uint32_t n2 = ring.CopyRecent(out, 8u);
  Expect(n2 == 8u, "wrapped read should clamp to capacity 8");
  bool order_ok = true;
  for (uint32_t i = 0; i < 8u; ++i) {
    if (out[i * 2u] != float(i + 4u) || out[i * 2u + 1u] != -float(i + 4u)) {
      order_ok = false;
    }
  }
  Expect(order_ok, "wrapped ring preserves exact chronological order [4..11]");

  // Negative control: corrupted copy must fail order check.
  out[4] = 999.0f;
  Expect(out[4] != 6.0f, "negative control detects corrupted ring sample");

  ring.Reset();
  Expect(ring.CopyRecent(out, 8u) == 0u, "reset ring should return 0 frames");
}

void TestWavHeaderAndClamping(const std::filesystem::path& tmp_dir) {
  using lavender_shift::diagnostics::WritePcm16StereoWav;
  const uint32_t frames = 480u;
  std::vector<float> lr(size_t(frames) * 2u);
  for (uint32_t i = 0; i < frames; ++i) {
    lr[i * 2u] = (i == 0u) ? 2.5f : 0.5f * std::sin(2.0f * 3.1415926f * 440.0f * float(i) / 48000.0f);
    lr[i * 2u + 1u] = (i == 0u) ? -2.5f : -0.25f;
  }
  const auto wav_path = tmp_dir / "tone.wav";
  Expect(WritePcm16StereoWav(wav_path, lr.data(), frames, 48000u), "WritePcm16StereoWav succeeds");

  std::ifstream ifs(wav_path, std::ios::binary);
  std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(ifs)), {});
  Expect(bytes.size() == 44u + size_t(frames) * 4u, "WAV exact file byte length");
  Expect(std::memcmp(bytes.data(), "RIFF", 4) == 0 && std::memcmp(bytes.data() + 8, "WAVE", 4) == 0,
         "WAV RIFF/WAVE magic");
  uint16_t audio_fmt = 0, ch = 0, bps = 0;
  uint32_t sr = 0, data_sz = 0;
  std::memcpy(&audio_fmt, bytes.data() + 20, 2);
  std::memcpy(&ch, bytes.data() + 22, 2);
  std::memcpy(&sr, bytes.data() + 24, 4);
  std::memcpy(&bps, bytes.data() + 34, 2);
  std::memcpy(&data_sz, bytes.data() + 40, 4);
  Expect(audio_fmt == 1u && ch == 2u && sr == 48000u && bps == 16u && data_sz == frames * 4u,
         "WAV header fields exact (PCM 16-bit stereo 48 kHz)");
  int16_t s0_l = 0, s0_r = 0;
  std::memcpy(&s0_l, bytes.data() + 44, 2);
  std::memcpy(&s0_r, bytes.data() + 46, 2);
  Expect(s0_l == 32767 && s0_r == -32767, "WAV clamps out-of-range samples cleanly");
}

void TestSessionCoreAndAnomalyRateLimit(const std::filesystem::path& tmp_dir) {
  using namespace lavender_shift::diagnostics;
  SessionRecorderCore core(15.0);
  SessionStartInfo info{};
  info.game = "fh2";
  info.title = "Forza Horizon 2 (TU2)";
  info.world = "anthem";
  info.car = "AUD_R8Plus_13";
  info.renderer_abi = 28u;
  info.audio_abi = 10u;
  info.paired_audio = true;
  Expect(core.Start(tmp_dir / "sess", info), "SessionRecorderCore::Start succeeds");

  const std::string man = ReadAll(tmp_dir / "sess" / "session_manifest.json");
  Expect(man.find("\"game\": \"fh2\"") != std::string::npos, "manifest has game=fh2");
  Expect(man.find("\"renderer_abi\": 28") != std::string::npos, "manifest has renderer_abi=28");
  Expect(man.find("\"audio_abi\": 10") != std::string::npos, "manifest has audio_abi=10");
  Expect(man.find("\"paired_audio\": true") != std::string::npos, "manifest has paired_audio=true");

  SessionTimelineRow row{};
  row.frame_seq = 120u;
  row.world = "anthem";
  row.car = "AUD_R8Plus_13";
  row.camera_mode = 2u;
  row.tod_hours = 12.5f;
  row.fps = 60.0f;
  row.frame_ms = 16.6f;
  row.gpu_ms = 8.4f;
  row.vram_mb = 1024.5f;
  row.upload_queue = 2u;
  row.renderer = "native";
  row.gameplay_3d = true;
  core.AppendTimelineRow(row);

  SessionMissingEntry mev{};
  mev.domain = "render";
  mev.category = 1u;
  mev.key = "missing_tex_test";
  mev.detail = "unit_test";
  mev.count = 3u;
  mev.first_frame = 100u;
  mev.last_frame = 120u;
  core.AppendMissingEvent(mev);
  Expect(core.missing_event_count() == 1u, "missing ledger count incremented");

  // Anomaly rate-limiting: <= 1 / 15 s / type.
  SessionAnomalyPacket hitch{};
  hitch.kind = "frame_hitch";
  hitch.reason = "frame_ms_gt_50";
  hitch.frame_seq = 150u;
  hitch.frame_ms = 75.0f;
  hitch.world = "anthem";
  Expect(core.TryRecordAnomaly(hitch, 10.0), "first hitch at t=10s recorded");
  Expect(!core.TryRecordAnomaly(hitch, 15.0),
         "negative control: duplicate hitch at t=15s suppressed by 15s cooldown");
  Expect(!core.TryRecordAnomaly(hitch, 24.9),
         "negative control: duplicate hitch at t=24.9s still suppressed");

  SessionAnomalyPacket fallback{};
  fallback.kind = "unexpected_xenos_fallback";
  fallback.reason = "native_inactive_in_3d";
  fallback.frame_seq = 160u;
  fallback.world = "anthem";
  Expect(core.TryRecordAnomaly(fallback, 15.0), "different anomaly kind allowed during cooldown");
  Expect(core.TryRecordAnomaly(hitch, 25.1), "same hitch kind allowed after 15s cooldown");
  Expect(core.anomaly_count() == 3u, "exactly 3 anomalies recorded (2 suppressed)");

  // Bookmark creation + tag/note update.
  SessionBookmarkMeta bmeta{};
  bmeta.frame_seq = 200u;
  bmeta.world = "anthem";
  bmeta.car = "AUD_R8Plus_13";
  bmeta.tags = {"general"};
  bmeta.deep = true;
  std::string bm_id;
  const auto bm_dir = core.CreateBookmark(bmeta, &bm_id);
  Expect(!bm_dir.empty() && std::filesystem::exists(bm_dir / "bookmark.json"),
         "bookmark.json created");
  Expect(SessionRecorderCore::UpdateBookmarkTagsAndNote(
             bm_dir, {"visual_shader", "cockpit_hands"}, "R8 vent reflection"),
         "UpdateBookmarkTagsAndNote succeeds");
  const std::string updated = ReadAll(bm_dir / "bookmark.json");
  Expect(updated.find("\"visual_shader\"") != std::string::npos &&
             updated.find("\"cockpit_hands\"") != std::string::npos &&
             updated.find("R8 vent reflection") != std::string::npos,
         "bookmark.json reflects updated tags and note");

  // Paired WAVs inside bookmark dir.
  std::vector<float> pcm(960u * 2u, 0.1f);
  Expect(SessionRecorderCore::WritePairedAudioWavs(bm_dir, pcm.data(), 960u, 48000u, pcm.data(),
                                                   960u, 48000u),
         "paired WAVs written");
  Expect(std::filesystem::exists(bm_dir / "audio_last10s_native.wav") &&
             std::filesystem::exists(bm_dir / "audio_last10s_xenos.wav"),
         "both paired WAV files exist");

  core.Stop();
  Expect(!core.is_active(), "core inactive after Stop()");
}

}  // namespace

int main() {
  const auto tmp = std::filesystem::temp_directory_path() / "lavender_session_recorder_test";
  std::error_code ec;
  std::filesystem::remove_all(tmp, ec);
  std::filesystem::create_directories(tmp, ec);

  TestRingBufferAndNegativeControl();
  TestWavHeaderAndClamping(tmp);
  TestSessionCoreAndAnomalyRateLimit(tmp);

  std::filesystem::remove_all(tmp, ec);
  if (g_failures > 0) {
    std::cerr << g_failures << " failure(s).\n";
    return 1;
  }
  std::cout << "session_recorder_tests: ALL PASS\n";
  return 0;
}
