#include <rex/cs_scheduler.h>
// FMOD's output played from its ring on the host (docs/PINYON_PARITY.md
// LP-4.5), Pinyon Shift's NN-4.4 port with FH2's addresses: FH2 links the
// same FMOD Ex Xenon output and XAudio2, and every hooked method maps exactly
// (docs/findings/systems.toml "FMOD output and XAudio2 voices").
//
// FMOD Ex's Xenon output creates the title's one XAudio2 engine and one float
// source voice, submits one looping buffer (its output ring) and then only
// polls the voice's GetState to learn how far playback has got. Every 5.33 ms
// the host Audio Worker runs the guest render-driver callback, which wakes the
// guest XAudio2 pass; in play that pass walks about 41 voices (XHV2's idle
// voice graph) to mix FMOD's one voice into the master. With
// lavender_native_audio_output on, the worker instead copies the next 256
// frames from FMOD's ring into the render-driver frame itself
// (rex::audio::HostFrameSource), and GetState answers FMOD's polls for its
// voice with the host's count of frames played. The guest graph then simply
// does not run: FMOD's guest voice stays started and frozen where it was.
//
// The guest path comes back on its own whenever something else needs the
// pass: a source voice other than FMOD's is started (a movie with sound, a
// remote talker), or the XAudio2 API was called less than
// lavender_xaudio2_idle_ms ago (voice creation, destruction, flushes and
// matrix changes around movie open and close). The hand-back waits until the
// host has played a whole number of ring lengths since it took over, so the
// frozen guest voice sits at the same ring offset as the host cursor; from
// then on GetState reports the guest's count plus the accumulated host
// offset. Neither switch touches the guest voice (no Stop, Start or
// resubmission), so the setting can be toggled live for an in-run A/B.
//
// lavender_native_audio_shadow keeps the guest path and, for every block,
// also builds the host block (and its neighbours a block earlier and later)
// and compares it with the frame the guest submitted; each second it logs the
// largest absolute difference, the SNR, the best-matching lag and the
// counter phase (how far the guest's SamplesPlayed moved from 256 a block).
//
// Hooks (Replacements in the style of fmod_stereo.cpp; the guest code is
// checked before use and v4 addresses come from tools/map-fh1-v4-addresses.py):
// observe-only on CreateSourceVoice, CreateSubmixVoice, SubmitSourceBuffer,
// Start, Stop, DestroyVoice, FlushSourceBuffers, SetOutputMatrix and
// SetEffectChain; GetState answers for FMOD's voice. No FMOD state layout is
// read: only the public XAUDIO2_BUFFER, XAUDIO2_VOICE_STATE and
// WAVEFORMATEXTENSIBLE structs (big-endian, 32-bit pointers) and the
// arguments FMOD passes. Interface slots: docs/findings/systems.toml.

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <numeric>
#include <string>
#include <string_view>

#include <fmt/format.h>
#include <rex/audio/host_frame_source.h>
#include <rex/cvar.h>
#include <rex/session_probe.h>
#include <rex/ppc/context.h>
#include <rex/ppc/func.h>
#include <rex/system/xmemory.h>

#include "guest_native/guest_native.h"
#include "diagnostics.h"
#include "diagnostics/stereo_ring_buffer.h"

REXCVAR_DEFINE_BOOL(lavender_native_audio_output, true, "Lavender Shift",
                    "Play FMOD's output ring on the host instead of running the game's "
                    "XAudio2 pass, falling back to the pass while a movie or another voice "
                    "plays")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_BOOL(lavender_native_audio_shadow, false, "Lavender Shift",
                    "Diagnostics: also build each audio block on the host and log how it "
                    "compares with the game's XAudio2 pass every second")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_UINT32(lavender_xaudio2_idle_ms, 1000, "Lavender Shift",
                      "With native audio output on, how long the game's XAudio2 pass keeps "
                      "running after the game last called the XAudio2 API")
    .range(0, 60000)
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_STRING(lavender_audio_dump_wav, "", "Audio",
                      "Optional path to dump synchronized 48 kHz 16-bit stereo PCM WAV of the "
                      "final host/guest audio render output (BS.775 downmixed when 5.1)")
    .lifecycle(rex::cvar::Lifecycle::kRequiresRestart);

REXCVAR_DECLARE(bool, lavender_guest_native);

// The original GetState, called from the replacement.
extern "C" REX_FUNC(__imp__sub_8319A498);

// Verification uses the scheduler's clock for host features that affect guest state.
static inline __attribute__((always_inline)) std::chrono::steady_clock::time_point CsSemanticNow() {
  if (rex::cs_scheduler::InActor())
    return std::chrono::steady_clock::time_point(std::chrono::nanoseconds(rex::cs_scheduler::Now()));
  return std::chrono::steady_clock::now();
}

namespace lavender_shift::guest_native {
namespace {

// Return addresses of FMOD's output init calls to CreateSourceVoice and
// SubmitSourceBuffer (the only calls from FMOD; base sub_82FFFC38, v4
// sub_830C0DC0), and the source voice's interface table.
constexpr uint32_t kFmodCreateReturn = 0x830EA0F8u;
constexpr uint32_t kFmodSubmitReturn = 0x830EA2C0u;
constexpr uint32_t kSourceVoiceTable = 0x8229E760u;

// Public XAudio2 values.
constexpr uint32_t kVoiceNoSamplesPlayed = 0x100;  // XAUDIO2_VOICE_NOSAMPLESPLAYED
constexpr uint32_t kLoopInfinite = 255;            // XAUDIO2_LOOP_INFINITE
constexpr uint16_t kFormatIeeeFloat = 3;           // WAVE_FORMAT_IEEE_FLOAT
constexpr uint16_t kFormatExtensible = 0xFFFE;     // WAVE_FORMAT_EXTENSIBLE
constexpr uint32_t kOutputRate = 48000;

constexpr uint32_t kBlock = rex::audio::kRenderFrameChannelSamples;
constexpr uint32_t kFrameWords = rex::audio::kRenderFrameWords;
constexpr size_t kMaxStartedVoices = 64;
constexpr uint32_t kMaxModeEvents = 256;
// Longest hand-back accepted, in blocks (about 0.34 s).
constexpr uint64_t kMaxAlignBlocks = 64;

using Clock = std::chrono::steady_clock;

int64_t NowNs() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(CsSemanticNow().time_since_epoch())
      .count();
}

uint8_t* Host(uint8_t* base, uint32_t address) {
  return base + address + rex::memory::detail::PhysicalHostOffset(address);
}
uint16_t Load16(uint8_t* base, uint32_t address) {
  uint16_t value;
  std::memcpy(&value, Host(base, address), sizeof(value));
  return std::byteswap(value);
}
uint32_t Load32(uint8_t* base, uint32_t address) {
  uint32_t value;
  std::memcpy(&value, Host(base, address), sizeof(value));
  return std::byteswap(value);
}
uint64_t Load64(uint8_t* base, uint32_t address) {
  uint64_t value;
  std::memcpy(&value, Host(base, address), sizeof(value));
  return std::byteswap(value);
}
void Store32(uint8_t* base, uint32_t address, uint32_t value) {
  value = std::byteswap(value);
  std::memcpy(Host(base, address), &value, sizeof(value));
}
void Store64(uint8_t* base, uint32_t address, uint64_t value) {
  value = std::byteswap(value);
  std::memcpy(Host(base, address), &value, sizeof(value));
}

// What FMOD's output init passed to XAudio2, as observed.
struct FmodOutput {
  // Where CreateSourceVoice writes FMOD's voice (its ppSourceVoice).
  uint32_t voice_slot = 0;
  bool format_seen = false;
  uint16_t format_tag = 0;
  uint16_t channels = 0;
  uint32_t rate = 0;
  uint16_t block_align = 0;
  uint16_t bits = 0;
  uint32_t subformat = 0;  // first word of the extensible sub-format GUID
  // From the looping SubmitSourceBuffer.
  uint32_t voice = 0;
  uint32_t ring = 0;
  uint32_t ring_bytes = 0;
  uint32_t ring_frames = 0;
  bool usable = false;
  std::string reason;
};

// A GetState result for FMOD's voice taken while no guest block ran, with the
// number of guest blocks completed at the time.
struct Observation {
  uint64_t samples = 0;
  uint64_t blocks = 0;
  bool valid = false;
};

struct State {
  std::atomic<uint8_t*> base{nullptr};

  std::mutex fmod_mutex;
  FmodOutput fmod;  // under fmod_mutex
  std::atomic<uint32_t> fmod_voice{0};
  std::atomic<uint32_t> fmod_generation{0};
  std::atomic<bool> fmod_started{false};

  // Steady-clock time of the last XAudio2 API call (FMOD's polls excluded).
  std::atomic<int64_t> last_api_ns{0};

  std::mutex voices_mutex;
  std::array<uint32_t, kMaxStartedVoices> started_voices{};  // under voices_mutex
  size_t started_count = 0;                                  // under voices_mutex
  std::atomic<uint32_t> others_started{0};

  // Guest blocks: odd while the guest callback (and so the pass) runs.
  std::atomic<uint64_t> epoch{0};

  std::mutex observation_mutex;
  Observation observation;  // under observation_mutex
  std::atomic<uint32_t> last_context{0};
  std::atomic<uint32_t> last_queued{1};

  // The switch. While native_active is set, GetState reports host_counter;
  // otherwise the guest's own count plus offset. The two agree at every switch.
  std::mutex switch_mutex;
  std::atomic<bool> native_active{false};
  std::atomic<uint64_t> host_counter{0};
  std::atomic<uint64_t> offset{0};
  // The guest voice's count while it is frozen (native).
  std::atomic<uint64_t> frozen_guest{0};
  // FMOD's ring length in frames; every offset is a multiple of it.
  std::atomic<uint64_t> ring_frames{1};
  // Bumped by every FMOD poll: FMOD writes its ring and then polls, so a
  // worker that acquires this sees the ring contents written before the poll.
  std::atomic<uint64_t> poll_seq{0};

  // Shadow diagnostics written by the GetState hook.
  std::atomic<uint64_t> phase_max_abs{0};
  std::atomic<uint64_t> phase_errors{0};
  std::atomic<uint64_t> observations{0};
  std::atomic<uint64_t> moved_while_native{0};

  // Optional native FMV stereo PCM source mixed directly on the host audio worker.
  std::mutex fmv_audio_mutex;
  NativeFmvAudioFn fmv_audio_fn = nullptr;
  void* fmv_audio_user = nullptr;
  std::atomic<bool> fmv_audio_active{false};

  // Optional Shift Engine native ForzaTech audio engine stereo PCM source.
  std::mutex native_engine_mutex;
  NativeFmvAudioFn native_engine_fn = nullptr;
  void* native_engine_user = nullptr;
  std::atomic<bool> native_engine_active{false};

  // Synchronized 48 kHz stereo PCM WAV dump & live stereo RMS monitor.
  std::mutex wav_mutex;
  std::ofstream wav_ofs;
  std::string wav_path;
  bool wav_opened = false;
  std::atomic<bool> wav_armed{true};
  std::atomic<bool> wav_finalized{false};
  std::atomic<bool> fmod_output_native_mode{false};
  uint64_t wav_data_bytes = 0;
  std::atomic<float> recent_rms_l{0.0f};
  std::atomic<float> recent_rms_r{0.0f};

  // Lock-free 10 s Xenos/guest FMOD stereo float32 ringbuffer (480,000 frames @ 48 kHz).
  std::once_flag xenos_ring_once;
  std::unique_ptr<diagnostics::StereoFloatRingBuffer> xenos_ring;
  std::atomic<bool> xenos_ring_ready{false};
  std::atomic<bool> xenos_ring_enabled{false};
};

State& S() {
  static State* state = new State;  // never destroyed: guest threads outlive statics
  return *state;
}

void WriteWavHeaderPlaceholder(std::ofstream& ofs) {
  uint8_t hdr[44]{};
  std::memcpy(hdr + 0, "RIFF", 4);
  std::memcpy(hdr + 8, "WAVEfmt ", 8);
  const uint32_t fmt_size = 16u;
  const uint16_t audio_fmt = 1u;  // PCM
  const uint16_t channels = 2u;
  const uint32_t sample_rate = kOutputRate;
  const uint16_t bits_per_sample = 16u;
  const uint16_t block_align = channels * (bits_per_sample / 8u);
  const uint32_t byte_rate = sample_rate * block_align;
  std::memcpy(hdr + 16, &fmt_size, 4);
  std::memcpy(hdr + 20, &audio_fmt, 2);
  std::memcpy(hdr + 22, &channels, 2);
  std::memcpy(hdr + 24, &sample_rate, 4);
  std::memcpy(hdr + 28, &byte_rate, 4);
  std::memcpy(hdr + 32, &block_align, 2);
  std::memcpy(hdr + 34, &bits_per_sample, 2);
  std::memcpy(hdr + 36, "data", 4);
  ofs.write(reinterpret_cast<const char*>(hdr), sizeof(hdr));
}

void FinalizeAudioDumpWavLocked(State& s) {
  if (!s.wav_opened || !s.wav_ofs.is_open()) return;
  const uint32_t data_sz =
      s.wav_data_bytes > 0xFFFFF000ull ? 0xFFFFF000u : static_cast<uint32_t>(s.wav_data_bytes);
  const uint32_t riff_sz = 36u + data_sz;
  s.wav_ofs.seekp(4, std::ios::beg);
  s.wav_ofs.write(reinterpret_cast<const char*>(&riff_sz), 4);
  s.wav_ofs.seekp(40, std::ios::beg);
  s.wav_ofs.write(reinterpret_cast<const char*>(&data_sz), 4);
  s.wav_ofs.flush();
  s.wav_ofs.close();
  s.wav_opened = false;
}

void TapRenderedAudioFrame(const uint32_t* frame) {
  if (!frame) return;
  State& s = S();
  constexpr float kBs775 = 0.7071067811865475f;  // sqrt(0.5)
  double sum_l2 = 0.0;
  double sum_r2 = 0.0;
  int16_t pcm[kBlock * 2u];
  for (uint32_t i = 0; i < kBlock; ++i) {
    const float fl_raw = std::bit_cast<float>(std::byteswap(frame[i]));
    const float fr_raw = std::bit_cast<float>(std::byteswap(frame[kBlock + i]));
    const float fc = std::bit_cast<float>(std::byteswap(frame[2u * kBlock + i]));
    const float fls = std::bit_cast<float>(std::byteswap(frame[4u * kBlock + i]));
    const float frs = std::bit_cast<float>(std::byteswap(frame[5u * kBlock + i]));
    const float l = std::clamp(fl_raw + kBs775 * fc + kBs775 * fls, -1.0f, 1.0f);
    const float r = std::clamp(fr_raw + kBs775 * fc + kBs775 * frs, -1.0f, 1.0f);
    sum_l2 += double(l) * double(l);
    sum_r2 += double(r) * double(r);
    pcm[i * 2u] = static_cast<int16_t>(std::lrint(l * 32767.0f));
    pcm[i * 2u + 1u] = static_cast<int16_t>(std::lrint(r * 32767.0f));
  }
  s.recent_rms_l.store(static_cast<float>(std::sqrt(sum_l2 / double(kBlock))),
                       std::memory_order_relaxed);
  s.recent_rms_r.store(static_cast<float>(std::sqrt(sum_r2 / double(kBlock))),
                       std::memory_order_relaxed);

  if (s.wav_finalized.load(std::memory_order_acquire)) return;
  if (!s.wav_armed.load(std::memory_order_acquire)) return;
  const std::string dump_path = REXCVAR_GET(lavender_audio_dump_wav);
  if (dump_path.empty()) return;

  std::lock_guard lock(s.wav_mutex);
  if (s.wav_finalized.load(std::memory_order_acquire)) return;
  if (!s.wav_opened) {
    const std::filesystem::path p(dump_path);
    std::error_code ec;
    if (p.has_parent_path()) std::filesystem::create_directories(p.parent_path(), ec);
    s.wav_ofs.open(p, std::ios::binary | std::ios::trunc);
    if (!s.wav_ofs.is_open()) return;
    WriteWavHeaderPlaceholder(s.wav_ofs);
    s.wav_path = dump_path;
    s.wav_data_bytes = 0;
    s.wav_opened = true;
  }
  s.wav_ofs.write(reinterpret_cast<const char*>(pcm), sizeof(pcm));
  s.wav_data_bytes += sizeof(pcm);
}

void PushXenosRingFrame(const uint32_t* frame) {
  if (!frame) return;
  State& s = S();
  if (!s.xenos_ring_enabled.load(std::memory_order_acquire) ||
      !s.xenos_ring_ready.load(std::memory_order_acquire)) {
    return;
  }
  constexpr float kBs775 = 0.7071067811865475f;  // sqrt(0.5)
  float lr[kBlock * 2u];
  for (uint32_t i = 0; i < kBlock; ++i) {
    const float fl_raw = std::bit_cast<float>(std::byteswap(frame[i]));
    const float fr_raw = std::bit_cast<float>(std::byteswap(frame[kBlock + i]));
    const float fc = std::bit_cast<float>(std::byteswap(frame[2u * kBlock + i]));
    const float fls = std::bit_cast<float>(std::byteswap(frame[4u * kBlock + i]));
    const float frs = std::bit_cast<float>(std::byteswap(frame[5u * kBlock + i]));
    lr[i * 2u] = std::clamp(fl_raw + kBs775 * fc + kBs775 * fls, -1.0f, 1.0f);
    lr[i * 2u + 1u] = std::clamp(fr_raw + kBs775 * fc + kBs775 * frs, -1.0f, 1.0f);
  }
  s.xenos_ring->PushInterleaved(lr, kBlock);
}

void TouchApi() { S().last_api_ns.store(NowNs(), std::memory_order_relaxed); }

void CaptureBase(uint8_t* base) {
  if (S().base.load(std::memory_order_relaxed) != base) {
    S().base.store(base, std::memory_order_release);
  }
}

// Hands FMOD back to the guest at once, without waiting for ring alignment
// (FMOD stopped, flushed or replaced its voice). The offset must stay a whole
// number of rings, or FMOD would write where the guest voice does not read,
// so the count FMOD sees jumps forward to the next ring boundary (by less
// than one ring) rather than back.
void ForceGuestNow() {
  State& s = S();
  std::lock_guard lock(s.switch_mutex);
  if (!s.native_active.load(std::memory_order_acquire)) return;
  const uint64_t ring = std::max<uint64_t>(s.ring_frames.load(std::memory_order_relaxed), 1);
  const uint64_t ahead = s.host_counter.load(std::memory_order_acquire) -
                         s.frozen_guest.load(std::memory_order_relaxed);
  s.offset.store((ahead + ring - 1) / ring * ring, std::memory_order_relaxed);
  s.native_active.store(false, std::memory_order_release);
  s.fmod_output_native_mode.store(false, std::memory_order_release);
}

void InvalidateFmod(std::string_view reason, bool voice_gone) {
  State& s = S();
  ForceGuestNow();
  {
    std::lock_guard lock(s.fmod_mutex);
    s.fmod.usable = false;
    s.fmod.reason = reason;
    if (voice_gone) {
      s.fmod.voice = 0;
      s.fmod_voice.store(0, std::memory_order_release);
      s.offset.store(0, std::memory_order_relaxed);
      s.fmod_started.store(false, std::memory_order_relaxed);
    }
  }
  s.fmod_generation.fetch_add(1, std::memory_order_acq_rel);
}

void ResetObservations() {
  std::lock_guard lock(S().observation_mutex);
  S().observation = {};
}

bool IsSourceVoice(uint8_t* base, uint32_t voice) {
  return voice && Load32(base, voice) == kSourceVoiceTable;
}

void AddStarted(uint32_t voice) {
  State& s = S();
  std::lock_guard lock(s.voices_mutex);
  for (size_t i = 0; i < s.started_count; ++i) {
    if (s.started_voices[i] == voice) return;
  }
  if (s.started_count < s.started_voices.size()) {
    s.started_voices[s.started_count++] = voice;
  }
  // A full table still counts the voice: the guest path stays on.
  s.others_started.fetch_add(1, std::memory_order_acq_rel);
}

void RemoveStarted(uint32_t voice) {
  State& s = S();
  std::lock_guard lock(s.voices_mutex);
  for (size_t i = 0; i < s.started_count; ++i) {
    if (s.started_voices[i] == voice) {
      s.started_voices[i] = s.started_voices[--s.started_count];
      s.others_started.fetch_sub(1, std::memory_order_acq_rel);
      return;
    }
  }
}

// ---- Observe-only hooks: they record and decline, so the original runs. ----

// CreateSourceVoice(this, ppSourceVoice, pSourceFormat, Flags, MaxFrequencyRatio, ...).
bool ObserveCreateSource(PPCContext& ctx, uint8_t* base) {
  CaptureBase(base);
  TouchApi();
  if (static_cast<uint32_t>(ctx.lr) != kFmodCreateReturn) return false;
  const uint32_t slot = ctx.r4.u32;
  const uint32_t format = ctx.r5.u32;
  if (!slot || !format) return false;
  // WAVEFORMATEX: tag +0, channels +2, rate +4, block align +12, bits +14,
  // cbSize +16; WAVEFORMATEXTENSIBLE adds the sub-format GUID at +24.
  FmodOutput seen;
  seen.voice_slot = slot;
  seen.format_seen = true;
  seen.format_tag = Load16(base, format + 0);
  seen.channels = Load16(base, format + 2);
  seen.rate = Load32(base, format + 4);
  seen.block_align = Load16(base, format + 12);
  seen.bits = Load16(base, format + 14);
  seen.subformat = seen.format_tag == kFormatExtensible && Load16(base, format + 16) >= 22
                       ? Load32(base, format + 24)
                       : 0;
  std::lock_guard lock(S().fmod_mutex);
  FmodOutput& fmod = S().fmod;
  fmod.voice_slot = seen.voice_slot;
  fmod.format_seen = true;
  fmod.format_tag = seen.format_tag;
  fmod.channels = seen.channels;
  fmod.rate = seen.rate;
  fmod.block_align = seen.block_align;
  fmod.bits = seen.bits;
  fmod.subformat = seen.subformat;
  return false;
}

bool ObserveApi(PPCContext&, uint8_t* base) {
  CaptureBase(base);
  TouchApi();
  return false;
}

// Why FMOD's ring cannot be played on the host, empty when it can.
std::string RingProblem(const FmodOutput& fmod, uint32_t flags, uint32_t play_begin,
                        uint32_t play_length, uint32_t loop_begin, uint32_t loop_length,
                        uint32_t loop_count) {
  if (!fmod.format_seen) return "create not observed";
  const bool is_float = fmod.format_tag == kFormatIeeeFloat ||
                        (fmod.format_tag == kFormatExtensible && fmod.subformat == 3);
  if (!is_float || fmod.bits != 32) return "not 32-bit float";
  if (fmod.channels != 2 && fmod.channels != 6) return "channels not 2 or 6";
  if (fmod.rate != kOutputRate) return "rate not 48000";
  if (fmod.block_align != fmod.channels * 4u) return "block align";
  if (!fmod.ring || !fmod.ring_frames || fmod.ring_bytes % fmod.block_align) return "ring size";
  if (flags != 0) return "buffer flags";
  if (play_begin != 0 || (play_length != 0 && play_length != fmod.ring_frames)) {
    return "play region";
  }
  if (loop_begin != 0 || (loop_length != 0 && loop_length != fmod.ring_frames)) {
    return "loop region";
  }
  if (loop_count != kLoopInfinite) return "not looping";
  return {};
}

// SubmitSourceBuffer(this, pBuffer, pBufferWMA). XAUDIO2_BUFFER: Flags +0,
// AudioBytes +4, pAudioData +8, PlayBegin +12, PlayLength +16, LoopBegin +20,
// LoopLength +24, LoopCount +28, pContext +32.
bool ObserveSubmit(PPCContext& ctx, uint8_t* base) {
  CaptureBase(base);
  TouchApi();
  if (static_cast<uint32_t>(ctx.lr) != kFmodSubmitReturn) return false;
  const uint32_t voice = ctx.r3.u32;
  const uint32_t buffer = ctx.r4.u32;
  if (!voice || !buffer) return false;
  State& s = S();
  const uint32_t flags = Load32(base, buffer + 0);
  const uint32_t bytes = Load32(base, buffer + 4);
  const uint32_t data = Load32(base, buffer + 8);
  const uint32_t play_begin = Load32(base, buffer + 12);
  const uint32_t play_length = Load32(base, buffer + 16);
  const uint32_t loop_begin = Load32(base, buffer + 20);
  const uint32_t loop_length = Load32(base, buffer + 24);
  const uint32_t loop_count = Load32(base, buffer + 28);
  const uint32_t context = Load32(base, buffer + 32);

  ForceGuestNow();
  FmodOutput snapshot;
  {
    std::lock_guard lock(s.fmod_mutex);
    FmodOutput& fmod = s.fmod;
    const bool new_voice = fmod.voice != voice;
    fmod.voice = voice;
    fmod.ring = data;
    fmod.ring_bytes = bytes;
    fmod.ring_frames = fmod.block_align ? bytes / fmod.block_align : 0;
    fmod.reason = RingProblem(fmod, flags, play_begin, play_length, loop_begin, loop_length,
                              loop_count);
    // The create wrote FMOD's voice to its slot: check that this is that voice.
    if (fmod.reason.empty() && fmod.voice_slot && Load32(base, fmod.voice_slot) != voice) {
      fmod.reason = "voice is not the created one";
    }
    fmod.usable = fmod.reason.empty();
    s.ring_frames.store(std::max<uint32_t>(fmod.ring_frames, 1), std::memory_order_relaxed);
    if (new_voice) {
      s.offset.store(0, std::memory_order_relaxed);
      s.fmod_started.store(false, std::memory_order_relaxed);
    }
    s.last_context.store(context, std::memory_order_relaxed);
    s.last_queued.store(1, std::memory_order_relaxed);
    s.fmod_voice.store(voice, std::memory_order_release);
    snapshot = fmod;
  }
  ResetObservations();
  s.fmod_generation.fetch_add(1, std::memory_order_acq_rel);
  diagnostics::RecordEvent(
      "audio.native_output_fmod",
      {{"voice", fmt::format("{:08X}", voice)},
       {"ring", fmt::format("{:08X}", snapshot.ring)},
       {"ring_bytes", std::to_string(snapshot.ring_bytes)},
       {"ring_frames", std::to_string(snapshot.ring_frames)},
       {"channels", std::to_string(snapshot.channels)},
       {"rate", std::to_string(snapshot.rate)},
       {"format_tag", fmt::format("{:04X}", snapshot.format_tag)},
       {"usable", snapshot.usable ? "1" : "0"},
       {"reason", snapshot.reason}});
  return false;
}

// Start(this, Flags, OperationSet).
bool ObserveStart(PPCContext& ctx, uint8_t* base) {
  CaptureBase(base);
  TouchApi();
  const uint32_t voice = ctx.r3.u32;
  if (voice && voice == S().fmod_voice.load(std::memory_order_acquire)) {
    S().fmod_started.store(true, std::memory_order_release);
    ResetObservations();
  } else if (IsSourceVoice(base, voice)) {
    AddStarted(voice);
  }
  return false;
}

// Stop(this, Flags, OperationSet).
bool ObserveStop(PPCContext& ctx, uint8_t* base) {
  CaptureBase(base);
  TouchApi();
  const uint32_t voice = ctx.r3.u32;
  if (voice && voice == S().fmod_voice.load(std::memory_order_acquire)) {
    S().fmod_started.store(false, std::memory_order_release);
    ForceGuestNow();
  } else {
    RemoveStarted(voice);
  }
  return false;
}

// DestroyVoice(this): the interface thunk.
bool ObserveDestroy(PPCContext& ctx, uint8_t* base) {
  CaptureBase(base);
  TouchApi();
  const uint32_t voice = ctx.r3.u32;
  RemoveStarted(voice);
  if (voice && voice == S().fmod_voice.load(std::memory_order_acquire)) {
    InvalidateFmod("voice destroyed", true);
  }
  return false;
}

// FlushSourceBuffers(this).
bool ObserveFlush(PPCContext& ctx, uint8_t* base) {
  CaptureBase(base);
  TouchApi();
  const uint32_t voice = ctx.r3.u32;
  if (voice && voice == S().fmod_voice.load(std::memory_order_acquire)) {
    InvalidateFmod("buffers flushed", false);
  }
  return false;
}

// ---- GetState(this, pVoiceState, Flags) ----
// XAUDIO2_VOICE_STATE: pCurrentBufferContext +0, BuffersQueued +4,
// SamplesPlayed +8 (u64, left alone with XAUDIO2_VOICE_NOSAMPLESPLAYED).

void RecordObservation(uint64_t samples, uint64_t blocks, bool shadow) {
  State& s = S();
  std::lock_guard lock(s.observation_mutex);
  Observation& last = s.observation;
  if (shadow && last.valid && s.fmod_started.load(std::memory_order_relaxed) &&
      blocks >= last.blocks) {
    const uint64_t expected = last.samples + kBlock * (blocks - last.blocks);
    const uint64_t phase = samples > expected ? samples - expected : expected - samples;
    s.observations.fetch_add(1, std::memory_order_relaxed);
    if (phase) {
      s.phase_errors.fetch_add(1, std::memory_order_relaxed);
      uint64_t seen = s.phase_max_abs.load(std::memory_order_relaxed);
      while (phase > seen &&
             !s.phase_max_abs.compare_exchange_weak(seen, phase, std::memory_order_relaxed)) {
      }
    }
  }
  last = {samples, blocks, true};
}

void CallOriginalGetState(PPCContext& ctx, uint8_t* base) {
  const uint64_t lr = ctx.lr;
  __imp__sub_8319A498(ctx, base);
  ctx.lr = lr;
}

bool AnswerGetStateLive(PPCContext& ctx, uint8_t* base) {
  State& s = S();
  const uint32_t voice = ctx.r3.u32;
  if (!voice || voice != s.fmod_voice.load(std::memory_order_acquire)) return false;
  const uint32_t state = ctx.r4.u32;
  const uint32_t flags = ctx.r5.u32;
  if (!state) return false;
  CaptureBase(base);
  s.poll_seq.fetch_add(1, std::memory_order_acq_rel);
  const bool shadow = REXCVAR_GET(lavender_native_audio_shadow);

  if (s.native_active.load(std::memory_order_acquire)) {
    const uint64_t samples = s.host_counter.load(std::memory_order_acquire);
    if (shadow) {
      // The frozen guest voice must not move while the host plays.
      CallOriginalGetState(ctx, base);
      if (!(flags & kVoiceNoSamplesPlayed) &&
          Load64(base, state + 8) != s.frozen_guest.load(std::memory_order_relaxed)) {
        s.moved_while_native.fetch_add(1, std::memory_order_relaxed);
      }
    }
    Store32(base, state + 0, s.last_context.load(std::memory_order_relaxed));
    Store32(base, state + 4, s.last_queued.load(std::memory_order_relaxed));
    if (!(flags & kVoiceNoSamplesPlayed)) Store64(base, state + 8, samples);
    return true;
  }

  const uint64_t before = s.epoch.load(std::memory_order_acquire);
  CallOriginalGetState(ctx, base);
  const uint64_t after = s.epoch.load(std::memory_order_acquire);
  s.last_context.store(Load32(base, state + 0), std::memory_order_relaxed);
  s.last_queued.store(Load32(base, state + 4), std::memory_order_relaxed);
  if (!(flags & kVoiceNoSamplesPlayed)) {
    const uint64_t samples = Load64(base, state + 8);
    // Only a poll that no guest block overlapped is an exact count.
    if (before == after && !(before & 1)) RecordObservation(samples, before / 2, shadow);
    const uint64_t offset = s.offset.load(std::memory_order_acquire);
    if (offset) Store64(base, state + 8, samples + offset);
  }
  return true;
}

bool AnswerGetState(PPCContext& ctx, uint8_t* base) {
  if (!rex::session_probe::Enabled()) return AnswerGetStateLive(ctx, base);
  const uint32_t voice = ctx.r3.u32, state = ctx.r4.u32, flags = ctx.r5.u32;
  if (!voice || !state) return false;
  const uint64_t key = (uint64_t(voice) << 32) | state;
  rex::session_probe::Scalar(rex::session_probe::Kind::kHostHook, key, flags);
  if (!rex::session_probe::Replaying()) {
    rex::session_probe::Suppress private_query;
    if (!AnswerGetStateLive(ctx, base)) CallOriginalGetState(ctx, base);
  }
  rex::session_probe::Blob(rex::session_probe::Kind::kHostHook, key, Host(base, state), 16);
  return true;
}

size_t GetStateWritten(const PPCContext& ctx, uint8_t*, GuestRange* ranges) {
  if (!ctx.r4.u32) return 0;
  ranges[0] = {ctx.r4.u32, 16};
  return 1;
}

bool Always() { return true; }

// Interface methods by slot (docs/findings/systems.toml). Sizes are the
// functions' .pdata lengths; the three interface thunks are 8 bytes.
Replacement get_state_replacement = {
    .name = "xaudio2.get_state",
    .guest_address = 0x8319A498u,
    .guest_code_size = 264,
    .guest_code_fnv1a = 0xC51870FB3F2565C3ull,
    .returns = kReturnNone,
    .enabled = Always,
    .native = AnswerGetState,
    .written = GetStateWritten,
};
Replacement submit_replacement = {
    .name = "xaudio2.submit_source_buffer",
    .guest_address = 0x8319A310u,
    .guest_code_size = 392,
    .guest_code_fnv1a = 0xC64B08A6A298E29Cull,
    .returns = kReturnR3,
    .enabled = Always,
    .native = ObserveSubmit,
    .written = nullptr,
};
Replacement start_replacement = {
    .name = "xaudio2.start",
    .guest_address = 0x83199FD0u,
    .guest_code_size = 340,
    .guest_code_fnv1a = 0x313AA2D54F0C4FAEull,
    .returns = kReturnR3,
    .enabled = Always,
    .native = ObserveStart,
    .written = nullptr,
};
Replacement stop_replacement = {
    .name = "xaudio2.stop",
    .guest_address = 0x8319A128u,
    .guest_code_size = 484,
    .guest_code_fnv1a = 0xD7E0B242DB0C4B91ull,
    .returns = kReturnR3,
    .enabled = Always,
    .native = ObserveStop,
    .written = nullptr,
};
Replacement destroy_replacement = {
    .name = "xaudio2.destroy_voice",
    .guest_address = 0x8319FF18u,
    .guest_code_size = 8,
    .guest_code_fnv1a = 0x84685983CF13FE20ull,
    .returns = kReturnNone,
    .enabled = Always,
    .native = ObserveDestroy,
    .written = nullptr,
};
Replacement flush_replacement = {
    .name = "xaudio2.flush_source_buffers",
    .guest_address = 0x83198B38u,
    .guest_code_size = 164,
    .guest_code_fnv1a = 0x18D463D4DCFD52A2ull,
    .returns = kReturnR3,
    .enabled = Always,
    .native = ObserveFlush,
    .written = nullptr,
};
Replacement create_source_replacement = {
    .name = "xaudio2.create_source_voice",
    .guest_address = 0x83191FA8u,
    .guest_code_size = 540,
    .guest_code_fnv1a = 0x546753523E78FF93ull,
    .returns = kReturnR3,
    .enabled = Always,
    .native = ObserveCreateSource,
    .written = nullptr,
};
Replacement create_submix_replacement = {
    .name = "xaudio2.create_submix_voice",
    .guest_address = 0x83192F58u,
    .guest_code_size = 440,
    .guest_code_fnv1a = 0xDA77BF79F3D97447ull,
    .returns = kReturnR3,
    .enabled = Always,
    .native = ObserveApi,
    .written = nullptr,
};
Replacement output_matrix_replacement = {
    .name = "xaudio2.set_output_matrix",
    .guest_address = 0x831999C8u,
    .guest_code_size = 8,
    .guest_code_fnv1a = 0x8607BD83D0759382ull,
    .returns = kReturnR3,
    .enabled = Always,
    .native = ObserveApi,
    .written = nullptr,
};
Replacement effect_chain_replacement = {
    .name = "xaudio2.set_effect_chain",
    .guest_address = 0x831999A0u,
    .guest_code_size = 8,
    .guest_code_fnv1a = 0x85E1DB83D054F73Full,
    .returns = kReturnR3,
    .enabled = Always,
    .native = ObserveApi,
    .written = nullptr,
};

// Whether a hook's guest code matched (checked now if no call has yet).
bool HookInstalled(const Replacement& replacement, uint8_t* base) {
  const int state = replacement.code_state.load(std::memory_order_acquire);
  if (state != 0) return state > 0;
  // Unchecked: the code bytes are still readable (retire_code.cpp checks
  // every replacement before it retires them).
  return HashGuestCode(base + replacement.guest_address, replacement.guest_code_size) ==
         replacement.guest_code_fnv1a;
}

// ---- The Audio Worker side ----

class FmodFrameSource final : public rex::audio::HostFrameSource {
 public:
  bool Accepts(uint32_t, uint32_t) override {
    // FH1 registers one render-driver client, XAudio2's.
    bool expected = false;
    return accepted_.compare_exchange_strong(expected, true);
  }

  bool BuildFrame(uint32_t* frame) override {
    if (!rex::session_probe::Enabled()) return BuildFrameLive(frame);
    const bool live = BuildFrameLive(frame);
    const bool built = rex::session_probe::Scalar(rex::session_probe::Kind::kHostHook,
        UINT64_C(0x4353303141554401), live, true);
    if (built) rex::session_probe::Bytes(rex::session_probe::Kind::kHostHook,
        UINT64_C(0x4353303141554402), frame, kFrameWords * sizeof(uint32_t));
    return built;
  }

  bool BuildFrameLive(uint32_t* frame) {
    State& s = S();
    Refresh();
    PendingEvent event;
    bool built = false;
    {
      std::lock_guard lock(s.switch_mutex);
      // A guest thread may have handed back at once (voice or ring gone).
      if (mode_ != Mode::kGuest && !s.native_active.load(std::memory_order_acquire)) {
        mode_ = Mode::kGuest;
        event = {"guest", "forced"};
        ++fallbacks_;
      }
      const char* blocker = NativeBlocker();
      const bool want = blocker == nullptr;
      if (mode_ == Mode::kGuest) {
        if (want && EnterNative()) {
          mode_ = Mode::kNative;
          event = {"native", "idle"};
        }
      } else if (!want) {
        if (mode_ == Mode::kNative) {
          mode_ = Mode::kHandingBack;
          handback_reason_ = blocker;
        }
      } else if (mode_ == Mode::kHandingBack) {
        mode_ = Mode::kNative;
      }
      if (mode_ == Mode::kHandingBack &&
          (s.host_counter.load(std::memory_order_relaxed) - native_start_) % ring_frames_ == 0) {
        LeaveNative();
        mode_ = Mode::kGuest;
        event = {"guest", handback_reason_};
        ++fallbacks_;
      }
      s.fmod_output_native_mode.store(mode_ != Mode::kGuest, std::memory_order_release);
      if (mode_ != Mode::kGuest) {
        const bool want_engine =
            (mode_ == Mode::kNative) && s.native_engine_active.load(std::memory_order_acquire);
        const bool need_engine_pcm = want_engine || (native_engine_fade_ > 0.0f);
        float eng_lr[kBlock * 2]{};
        bool got_engine = false;
        if (need_engine_pcm) {
          got_engine = PullNativeAudioEngine(eng_lr);
          if (!got_engine) native_engine_fade_ = 0.0f;
        }
        const float fade_start = native_engine_fade_;
        const float fade_step = want_engine ? 0.5f : -0.5f;  // 2 blocks = 512 samples (10.6 ms)
        const float fade_end = std::clamp(fade_start + fade_step, 0.0f, 1.0f);
        if (got_engine && fade_start >= 1.0f && fade_end >= 1.0f) {
          if (IsGuestVoPassthroughActive()) {
            ReadBlock(s.host_counter.load(std::memory_order_relaxed), frame, true);
            PushXenosRingFrame(frame);
            for (uint32_t i = 0; i < kBlock; ++i) {
              const float fl = std::clamp(Float(frame[i]) + eng_lr[i * 2u], -1.0f, 1.0f);
              const float fr = std::clamp(Float(frame[kBlock + i]) + eng_lr[i * 2u + 1u], -1.0f, 1.0f);
              frame[i] = std::byteswap(std::bit_cast<uint32_t>(fl));
              frame[kBlock + i] = std::byteswap(std::bit_cast<uint32_t>(fr));
            }
          } else {
            if (s.xenos_ring_enabled.load(std::memory_order_acquire) &&
                s.xenos_ring_ready.load(std::memory_order_acquire)) {
              uint32_t xenos_tmp[kFrameWords];
              ReadBlock(s.host_counter.load(std::memory_order_relaxed), xenos_tmp, true);
              PushXenosRingFrame(xenos_tmp);
            }
            for (uint32_t i = 0; i < kBlock; ++i) {
              frame[i] = std::byteswap(std::bit_cast<uint32_t>(std::clamp(eng_lr[i * 2u], -1.0f, 1.0f)));
              frame[kBlock + i] =
                  std::byteswap(std::bit_cast<uint32_t>(std::clamp(eng_lr[i * 2u + 1u], -1.0f, 1.0f)));
            }
            std::fill(frame + 2u * kBlock, frame + kFrameWords, 0u);
          }
          MixNativeFmvAudio(frame);
          s.host_counter.fetch_add(kBlock, std::memory_order_acq_rel);
        } else {
          ReadBlock(s.host_counter.load(std::memory_order_relaxed), frame, true);
          PushXenosRingFrame(frame);
          if (got_engine && (fade_start > 0.0f || fade_end > 0.0f)) {
            const float inv_n = 1.0f / float(kBlock);
            for (uint32_t i = 0; i < kBlock; ++i) {
              const float w = fade_start + (fade_end - fade_start) * (float(i) * inv_n);
              const float g = 1.0f - w;
              const float fl = std::clamp(Float(frame[i]) * g + eng_lr[i * 2u] * w, -1.0f, 1.0f);
              const float fr =
                  std::clamp(Float(frame[kBlock + i]) * g + eng_lr[i * 2u + 1u] * w, -1.0f, 1.0f);
              frame[i] = std::byteswap(std::bit_cast<uint32_t>(fl));
              frame[kBlock + i] = std::byteswap(std::bit_cast<uint32_t>(fr));
              for (uint32_t ch = 2u; ch < 6u; ++ch) {
                const float fc = Float(frame[ch * kBlock + i]) * g;
                frame[ch * kBlock + i] = std::byteswap(std::bit_cast<uint32_t>(fc));
              }
            }
          }
          MixNativeFmvAudio(frame);
          s.host_counter.fetch_add(kBlock, std::memory_order_acq_rel);
        }
        native_engine_fade_ = got_engine ? fade_end : 0.0f;
        ++native_blocks_;
        built = true;
      } else if (s.fmv_audio_active.load(std::memory_order_acquire) &&
                 !s.fmod_started.load(std::memory_order_acquire)) {
        std::fill(frame, frame + kFrameWords, 0u);
        MixNativeFmvAudio(frame);
        built = true;
      }
    }
    if (event.mode) LogMode(event);
    if (built) {
      TapRenderedAudioFrame(frame);
      MaybeLog();
    }
    return built;
  }

  void GuestBlockBegin() override {
    State& s = S();
    if (REXCVAR_GET(lavender_native_audio_shadow)) PrepareShadow();
    s.epoch.fetch_add(1, std::memory_order_acq_rel);
  }

  void GuestBlockEnd() override {
    S().epoch.fetch_add(1, std::memory_order_acq_rel);
    ++guest_blocks_;
    {
      std::lock_guard lock(shadow_mutex_);
      shadow_pending_ = false;
    }
    MaybeLog();
  }

  void ObserveGuestFrame(const uint32_t* frame) override {
    TapRenderedAudioFrame(frame);
    PushXenosRingFrame(frame);
    std::lock_guard lock(shadow_mutex_);
    if (!shadow_pending_) return;
    shadow_pending_ = false;
    ++shadow_.blocks;
    for (uint32_t i = 0; i < kFrameWords; ++i) {
      const float guest = Float(frame[i]);
      shadow_.signal += double(guest) * guest;
      const uint32_t channel = i / kBlock;
      if (channel < 6) shadow_.guest_channel[channel] += double(guest) * guest;
      if (lag_valid_[1]) {
        const float host = Float(lag_frames_[1][i]);
        shadow_.host += double(host) * host;
        if (channel < 6) shadow_.host_channel[channel] += double(host) * host;
      }
      for (size_t lag = 0; lag < kLags; ++lag) {
        if (!lag_valid_[lag]) continue;
        const float difference = guest - Float(lag_frames_[lag][i]);
        shadow_.noise[lag] += double(difference) * difference;
        shadow_.max_abs[lag] = std::max(shadow_.max_abs[lag], std::abs(difference));
      }
    }
    for (size_t lag = 0; lag < kLags; ++lag) shadow_.compared[lag] += lag_valid_[lag] ? 1 : 0;
  }

 private:
  enum class Mode { kGuest, kNative, kHandingBack };
  struct PendingEvent {
    const char* mode = nullptr;
    const char* reason = nullptr;
  };
  // Shadow lags in blocks: the block before the guest's count, at it, after it.
  static constexpr size_t kLags = 3;
  static constexpr int kLagBlocks[kLags] = {-1, 0, 1};
  struct ShadowStats {
    uint64_t blocks = 0;
    double signal = 0;
    double host = 0;  // energy of the block at the guest's count
    std::array<double, 6> guest_channel{}, host_channel{};
    std::array<double, kLags> noise{};
    std::array<float, kLags> max_abs{};
    std::array<uint64_t, kLags> compared{};
  };

  static float Float(uint32_t big_endian) {
    return std::bit_cast<float>(std::byteswap(big_endian));
  }

  // Picks up a new FMOD output (or its loss) from the hooks.
  void Refresh() {
    State& s = S();
    const uint32_t generation = s.fmod_generation.load(std::memory_order_acquire);
    if (generation == generation_) return;
    generation_ = generation;
    uint8_t* base = s.base.load(std::memory_order_acquire);
    FmodOutput fmod;
    {
      std::lock_guard lock(s.fmod_mutex);
      fmod = s.fmod;
    }
    usable_ = fmod.usable && base;
    ring_frames_ = fmod.ring_frames ? fmod.ring_frames : 1;
    // The hand-back waits for the host to have played whole rings; with a
    // ring that is not a multiple of a block that can take ring/gcd blocks.
    if (usable_ && ring_frames_ / std::gcd(ring_frames_, uint64_t(kBlock)) > kMaxAlignBlocks) {
      usable_ = false;
      diagnostics::RecordEvent("audio.native_output_unavailable",
                               {{"reason", "ring not block aligned"},
                                {"ring_frames", std::to_string(ring_frames_)}});
    }
    channels_ = fmod.channels;
    ring_ = usable_ ? reinterpret_cast<const uint32_t*>(Host(base, fmod.ring)) : nullptr;
    if (usable_ && !hooks_checked_) {
      hooks_checked_ = true;
      for (const Replacement* hook :
           {&get_state_replacement, &submit_replacement, &start_replacement, &stop_replacement,
            &destroy_replacement, &flush_replacement, &create_source_replacement}) {
        if (!HookInstalled(*hook, base)) {
          hooks_ok_ = false;
          diagnostics::RecordEvent("audio.native_output_unavailable",
                                   {{"reason", "guest code mismatch"}, {"hook", hook->name}});
        }
      }
    }
    // A new output always arrives in guest mode (its hooks force the hand-back
    // first), so no native window spans two rings.
  }

  // Null when the host may play FMOD's ring now, otherwise why not.
  const char* NativeBlocker() const {
    State& s = S();
    if (!REXCVAR_GET(lavender_native_audio_output)) return "setting off";
    if (!REXCVAR_GET(lavender_guest_native)) return "guest_native off";
    if (!usable_ || !hooks_ok_) return "no usable fmod output";
    if (!s.fmod_started.load(std::memory_order_acquire)) return "fmod voice stopped";
    if (s.others_started.load(std::memory_order_acquire)) return "other voice started";
    const int64_t idle_ns = int64_t(REXCVAR_GET(lavender_xaudio2_idle_ms)) * 1000000;
    if (NowNs() - s.last_api_ns.load(std::memory_order_relaxed) < idle_ns) return "api activity";
    return nullptr;
  }

  // Guest to host at a block boundary: needs a poll taken since the last guest
  // block, so the frozen count is exact. Under switch_mutex.
  bool EnterNative() {
    State& s = S();
    Observation observation;
    {
      std::lock_guard lock(s.observation_mutex);
      observation = s.observation;
    }
    if (!observation.valid || observation.blocks != s.epoch.load(std::memory_order_acquire) / 2) {
      return false;
    }
    const uint64_t counter = observation.samples + s.offset.load(std::memory_order_relaxed);
    s.frozen_guest.store(observation.samples, std::memory_order_relaxed);
    s.host_counter.store(counter, std::memory_order_release);
    native_start_ = counter;
    s.native_active.store(true, std::memory_order_release);
    ++switches_;
    return true;
  }

  // Host to guest once the host has played whole rings since it took over, so
  // the frozen guest voice is at the host cursor's ring offset. Under
  // switch_mutex.
  void LeaveNative() {
    State& s = S();
    s.offset.store(s.host_counter.load(std::memory_order_relaxed) -
                       s.frozen_guest.load(std::memory_order_relaxed),
                   std::memory_order_release);
    s.native_active.store(false, std::memory_order_release);
    ++switches_;
  }

  // 256 frames of FMOD's ring from `counter` into the planar six-channel
  // frame; stereo fills the two front channels. Both sides are big-endian.
  void ReadBlock(uint64_t counter, uint32_t* frame, bool acquire) const {
    if (acquire) (void)S().poll_seq.load(std::memory_order_acquire);
    uint64_t position = counter % ring_frames_;
    const uint32_t channels = channels_;
    for (uint32_t i = 0; i < kBlock; ++i) {
      const uint32_t* source = ring_ + position * channels;
      for (uint32_t channel = 0; channel < channels; ++channel) {
        frame[channel * kBlock + i] = source[channel];
      }
      if (++position == ring_frames_) position = 0;
    }
    std::fill(frame + channels * kBlock, frame + kFrameWords, 0u);
  }

  bool PullNativeAudioEngine(float* out_lr) const {
    State& s = S();
    NativeFmvAudioFn fn = nullptr;
    void* user = nullptr;
    {
      std::lock_guard lock(s.native_engine_mutex);
      fn = s.native_engine_fn;
      user = s.native_engine_user;
    }
    if (!fn) return false;
    return fn(user, out_lr, int(kBlock)) > 0;
  }

  void MixNativeFmvAudio(uint32_t* frame) const {
    State& s = S();
    if (!s.fmv_audio_active.load(std::memory_order_acquire)) return;
    NativeFmvAudioFn fn = nullptr;
    void* user = nullptr;
    {
      std::lock_guard lock(s.fmv_audio_mutex);
      fn = s.fmv_audio_fn;
      user = s.fmv_audio_user;
    }
    if (!fn) return;
    float lr[kBlock * 2]{};
    const int got = fn(user, lr, int(kBlock));
    if (got <= 0) return;
    const uint32_t n = std::min<uint32_t>(uint32_t(got), kBlock);
    for (uint32_t i = 0; i < n; ++i) {
      const float fl = std::clamp(Float(frame[i]) + lr[i * 2u], -1.0f, 1.0f);
      const float fr = std::clamp(Float(frame[kBlock + i]) + lr[i * 2u + 1u], -1.0f, 1.0f);
      frame[i] = std::byteswap(std::bit_cast<uint32_t>(fl));
      frame[kBlock + i] = std::byteswap(std::bit_cast<uint32_t>(fr));
    }
  }

  // Before a guest block: the host's blocks at the guest's count and a block
  // either side, for ObserveGuestFrame to compare.
  void PrepareShadow() {
    State& s = S();
    if (mode_ != Mode::kGuest || !usable_ || !ring_ ||
        !s.fmod_started.load(std::memory_order_acquire)) {
      return;
    }
    Observation observation;
    {
      std::lock_guard lock(s.observation_mutex);
      observation = s.observation;
    }
    const uint64_t blocks = s.epoch.load(std::memory_order_acquire) / 2;
    if (!observation.valid || observation.blocks > blocks) return;
    const uint64_t count = observation.samples + kBlock * (blocks - observation.blocks);
    std::lock_guard lock(shadow_mutex_);
    for (size_t lag = 0; lag < kLags; ++lag) {
      const int64_t start = int64_t(count) + int64_t(kLagBlocks[lag]) * kBlock;
      lag_valid_[lag] = start >= 0;
      if (lag_valid_[lag]) ReadBlock(uint64_t(start), lag_frames_[lag].data(), lag == 0);
    }
    shadow_pending_ = true;
  }

  static std::string Snr(double signal, double noise) {
    if (noise == 0) return signal == 0 ? "silent" : "exact";
    if (signal == 0) return "-inf";
    return fmt::format("{:.1f}", 10.0 * std::log10(signal / noise));
  }

  void LogMode(const PendingEvent& event) {
    if (mode_events_ >= kMaxModeEvents) return;
    ++mode_events_;
    State& s = S();
    diagnostics::RecordEvent(
        "audio.native_output_mode",
        {{"mode", event.mode},
         {"reason", event.reason ? event.reason : ""},
         {"host_counter", std::to_string(s.host_counter.load(std::memory_order_relaxed))},
         {"offset", std::to_string(s.offset.load(std::memory_order_relaxed))},
         {"ring_frames", std::to_string(ring_frames_)},
         {"switches", std::to_string(switches_)},
         {"fallbacks", std::to_string(fallbacks_)}});
  }

  // Once a second while shadow mode is on.
  void MaybeLog() {
    if (!REXCVAR_GET(lavender_native_audio_shadow)) return;
    const int64_t now = NowNs();
    if (now - last_log_ns_ < 1000000000) return;
    last_log_ns_ = now;
    State& s = S();
    ShadowStats stats;
    {
      std::lock_guard lock(shadow_mutex_);
      stats = shadow_;
      shadow_ = {};
    }
    size_t best = 1;
    for (size_t lag = 0; lag < kLags; ++lag) {
      if (stats.compared[lag] == stats.blocks && stats.noise[lag] < stats.noise[best]) best = lag;
    }
    const uint64_t samples = stats.blocks * kFrameWords;
    diagnostics::RecordEvent(
        "audio.native_output_shadow",
        {{"mode", mode_ == Mode::kGuest ? "guest" : "native"},
         {"blocks", std::to_string(stats.blocks)},
         {"max_abs_diff", fmt::format("{:.9g}", stats.max_abs[1])},
         {"snr_db", Snr(stats.signal, stats.noise[1])},
         {"best_lag_blocks", std::to_string(kLagBlocks[best])},
         {"best_snr_db", Snr(stats.signal, stats.noise[best])},
         {"guest_rms",
          fmt::format("{:.6g}", samples ? std::sqrt(stats.signal / double(samples)) : 0.0)},
         {"host_rms",
          fmt::format("{:.6g}", samples ? std::sqrt(stats.host / double(samples)) : 0.0)},
         {"guest_channels", fmt::format("{:.3g} {:.3g} {:.3g} {:.3g} {:.3g} {:.3g}",
                                        stats.guest_channel[0], stats.guest_channel[1],
                                        stats.guest_channel[2], stats.guest_channel[3],
                                        stats.guest_channel[4], stats.guest_channel[5])},
         {"host_channels", fmt::format("{:.3g} {:.3g} {:.3g} {:.3g} {:.3g} {:.3g}",
                                       stats.host_channel[0], stats.host_channel[1],
                                       stats.host_channel[2], stats.host_channel[3],
                                       stats.host_channel[4], stats.host_channel[5])},
         {"phase_max_abs", std::to_string(s.phase_max_abs.exchange(0, std::memory_order_relaxed))},
         {"phase_errors", std::to_string(s.phase_errors.exchange(0, std::memory_order_relaxed))},
         {"observations", std::to_string(s.observations.exchange(0, std::memory_order_relaxed))},
         {"moved_while_native",
          std::to_string(s.moved_while_native.exchange(0, std::memory_order_relaxed))},
         {"guest_blocks", std::to_string(guest_blocks_)},
         {"native_blocks", std::to_string(native_blocks_)},
         {"switches", std::to_string(switches_)},
         {"fallbacks", std::to_string(fallbacks_)}});
  }

  std::atomic<bool> accepted_{false};

  // Audio Worker only.
  Mode mode_ = Mode::kGuest;
  uint32_t generation_ = 0;
  bool usable_ = false;
  bool hooks_checked_ = false;
  bool hooks_ok_ = true;
  const uint32_t* ring_ = nullptr;
  uint64_t ring_frames_ = 1;
  uint32_t channels_ = 0;
  uint64_t native_start_ = 0;
  const char* handback_reason_ = "";
  uint64_t switches_ = 0;
  uint64_t fallbacks_ = 0;
  uint64_t guest_blocks_ = 0;
  uint64_t native_blocks_ = 0;
  float native_engine_fade_ = 0.0f;
  uint32_t mode_events_ = 0;
  int64_t last_log_ns_ = 0;

  std::mutex shadow_mutex_;
  bool shadow_pending_ = false;               // under shadow_mutex_
  std::array<bool, kLags> lag_valid_{};       // under shadow_mutex_
  std::array<std::array<uint32_t, kFrameWords>, kLags> lag_frames_{};  // under shadow_mutex_
  ShadowStats shadow_;                         // under shadow_mutex_
};

// Offered to the render-driver client the title registers at boot; never
// destroyed, as the Audio Worker may run until process exit.
const bool frame_source_registered = [] {
  rex::audio::SetHostFrameSource(new FmodFrameSource);
  return true;
}();

}  // namespace

void SetNativeFmvAudioSource(NativeFmvAudioFn fn, void* user) {
  State& s = S();
  std::lock_guard lock(s.fmv_audio_mutex);
  s.fmv_audio_fn = fn;
  s.fmv_audio_user = user;
  s.fmv_audio_active.store(fn != nullptr, std::memory_order_release);
}

bool IsNativeFmvAudioActive() {
  return S().fmv_audio_active.load(std::memory_order_acquire);
}

void SetNativeAudioEngineSource(NativeFmvAudioFn fn, void* user) {
  State& s = S();
  std::lock_guard lock(s.native_engine_mutex);
  if (fn != nullptr) {
    s.native_engine_fn = fn;
    s.native_engine_user = user;
    s.native_engine_active.store(true, std::memory_order_release);
  } else {
    s.native_engine_active.store(false, std::memory_order_release);
    if (user == nullptr) {
      s.native_engine_fn = nullptr;
      s.native_engine_user = nullptr;
    }
  }
}

bool IsNativeAudioEngineActive() {
  return S().native_engine_active.load(std::memory_order_acquire);
}

void SetAudioDumpWavArmed(bool armed) {
  S().wav_armed.store(armed, std::memory_order_release);
}

bool IsAudioDumpWavArmed() {
  return S().wav_armed.load(std::memory_order_acquire);
}

bool IsFmodOutputInNativeMode() {
  return S().fmod_output_native_mode.load(std::memory_order_acquire);
}

void FinalizeAudioDumpWav() {
  State& s = S();
  if (s.wav_finalized.exchange(true, std::memory_order_acq_rel)) return;
  std::lock_guard lock(s.wav_mutex);
  FinalizeAudioDumpWavLocked(s);
}

void GetRecentAudioBlockRms(float& out_l, float& out_r) {
  State& s = S();
  out_l = s.recent_rms_l.load(std::memory_order_relaxed);
  out_r = s.recent_rms_r.load(std::memory_order_relaxed);
}

void SetXenosAudioRingEnabled(bool enabled) {
  State& s = S();
  if (enabled) {
    std::call_once(s.xenos_ring_once, [&s] {
      s.xenos_ring = std::make_unique<diagnostics::StereoFloatRingBuffer>(kOutputRate * 10u);
      s.xenos_ring_ready.store(true, std::memory_order_release);
    });
  }
  s.xenos_ring_enabled.store(enabled, std::memory_order_release);
}

bool IsXenosAudioRingEnabled() {
  return S().xenos_ring_enabled.load(std::memory_order_acquire);
}

uint32_t CopyRecentXenosPcm(float* out_interleaved_lr, uint32_t max_frames,
                            uint32_t* out_sample_rate) {
  if (out_sample_rate) *out_sample_rate = kOutputRate;
  State& s = S();
  if (!out_interleaved_lr || max_frames == 0u ||
      !s.xenos_ring_ready.load(std::memory_order_acquire)) {
    return 0u;
  }
  return s.xenos_ring->CopyRecent(out_interleaved_lr, max_frames);
}

void ResetXenosAudioRing() {
  State& s = S();
  if (s.xenos_ring_ready.load(std::memory_order_acquire)) {
    s.xenos_ring->Reset();
  }
}

}  // namespace lavender_shift::guest_native

LAVENDER_GUEST_NATIVE(8319A498, ::lavender_shift::guest_native::get_state_replacement)
LAVENDER_GUEST_NATIVE(8319A310, ::lavender_shift::guest_native::submit_replacement)
LAVENDER_GUEST_NATIVE(83199FD0, ::lavender_shift::guest_native::start_replacement)
LAVENDER_GUEST_NATIVE(8319A128, ::lavender_shift::guest_native::stop_replacement)
LAVENDER_GUEST_NATIVE(8319FF18, ::lavender_shift::guest_native::destroy_replacement)
LAVENDER_GUEST_NATIVE(83198B38, ::lavender_shift::guest_native::flush_replacement)
LAVENDER_GUEST_NATIVE(83191FA8, ::lavender_shift::guest_native::create_source_replacement)
LAVENDER_GUEST_NATIVE(83192F58, ::lavender_shift::guest_native::create_submix_replacement)
LAVENDER_GUEST_NATIVE(831999C8, ::lavender_shift::guest_native::output_matrix_replacement)
LAVENDER_GUEST_NATIVE(831999A0, ::lavender_shift::guest_native::effect_chain_replacement)
