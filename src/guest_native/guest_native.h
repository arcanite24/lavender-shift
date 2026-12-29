#pragma once

// Hand-written native replacements of hot recompiled guest functions, after
// Pinyon Shift's src/guest_native (docs/PINYON_PARITY.md LP-4.3).
//
// Every generated function `sub_X` is a weak alias of `__imp__sub_X`, so a
// strong `sub_X` defined here replaces it at every direct and indirect call
// while `__imp__sub_X` stays the original. LAVENDER_GUEST_NATIVE defines that
// strong symbol for the build's variant (base disc or v4) and routes each
// call through Dispatch, which:
//
// - checks once that the guest code at the address hashes to what the
//   replacement was written against, and otherwise runs the original for
//   good (a different executable or title update);
// - runs the native body when the global switch and the replacement's own
//   cvar are on; the body may decline an input (return false) and the
//   original then runs, so rare paths (errors, special values) need no port;
// - every Nth call when lavender_guest_native_verify is N, runs the
//   native body on a copy of the registers with the memory it writes saved
//   and restored, then the original for real, and compares return values,
//   non-volatile registers and the written memory. The original's results
//   are what the game keeps; mismatches are logged with their inputs.

#include <atomic>
#include <cstddef>
#include <cstdint>

#include <rex/ppc/context.h>
#include <rex/ppc/func.h>

namespace lavender_shift::guest_native {

// Registers a replacement returns, compared in verify mode.
enum ReturnRegisters : uint32_t {
  kReturnNone = 0,
  kReturnR3 = 1u << 0,
  kReturnF1 = 1u << 1,
  kReturnV3 = 1u << 2,
};

struct GuestRange {
  uint32_t address;
  uint32_t size;
};

constexpr size_t kMaxWrittenRanges = 4;

struct Stats {
  std::atomic<uint64_t> native{0};
  std::atomic<uint64_t> declined{0};
  std::atomic<uint64_t> original{0};
  std::atomic<uint64_t> verified{0};
  std::atomic<uint64_t> mismatched{0};
  // Time spent in the verified calls, native and original.
  std::atomic<uint64_t> native_ns{0};
  std::atomic<uint64_t> original_ns{0};
};

struct Replacement {
  // Short stable name for logs and the backlog, e.g. "crt.pow".
  const char* name;
  // Guest address in this build and the guest code checked before first use.
  uint32_t guest_address;
  uint32_t guest_code_size;
  uint64_t guest_code_fnv1a;
  uint32_t returns;
  // The replacement's own switch (its cvar).
  bool (*enabled)();
  // The native body: true when it handled the call, false to run the original.
  bool (*native)(PPCContext& ctx, uint8_t* base);
  // Guest memory the body may write for this input; null when it writes none.
  size_t (*written)(const PPCContext& ctx, uint8_t* base, GuestRange* ranges);
  // Optional verify mode for a body accepted within a tolerance instead of
  // bit for bit (NN-4.3's DSP twins): it replaces the comparison above, must
  // run `original` on the real registers and memory and leave its results, and
  // updates `stats.verified`, `declined` and `mismatched` itself.
  void (*verify)(Replacement& self, PPCFunc* original, PPCContext& ctx, uint8_t* base) = nullptr;
  // Optional CPU profiler stage tag (0 = uninstrumented, or 1 + uint8_t(diagnostics::CpuStage)).
  uint8_t cpu_prof_stage = 0;
  Stats stats;
  // 0 unchecked, 1 guest code matches, -1 it does not (original only).
  std::atomic<int> code_state{0};
};

void Dispatch(Replacement& replacement, PPCFunc* original, PPCContext& ctx, uint8_t* base);

// Every replacement in the build, listed at static initialization so their
// guest code can be checked before the code bytes are retired (NN-6.7).
struct Declared {
  explicit Declared(Replacement& replacement);
};
// Checks the guest code of every declared replacement now, as its first call
// would; returns how many matched.
size_t CheckAllGuestCode(uint8_t* base);

// Writes one summary event per replacement that ran (route end, shutdown).
void RecordSummary();

// FNV-1a 64 over guest code bytes, as stored in Replacement.
uint64_t HashGuestCode(const uint8_t* code, uint32_t size);

// Optional native FMV stereo PCM callback (48 kHz interleaved L/R floats) mixed
// directly into FmodFrameSource without triggering guest XAudio2 voice hand-back.
using NativeFmvAudioFn = int (*)(void* user, float* out_interleaved_lr, int frames);
void SetNativeFmvAudioSource(NativeFmvAudioFn fn, void* user);
bool IsNativeFmvAudioActive();

// Optional Shift Engine native ForzaTech audio engine stereo PCM callback.
void SetNativeAudioEngineSource(NativeFmvAudioFn fn, void* user);
bool IsNativeAudioEngineActive();

// Live station index observed from guest CRadioSystem (-1 if not yet observed).
int32_t GetGuestRadioStation(int32_t* out_off_index = nullptr);

// Live guest CRadioStation -> CRadioSong (+308/+300, RS+104/+196 -> +60 fmodname,
// live position_ms from RS+720 / st+296 / st+292) with interstitial +296 & 0x8344C7F8 fallbacks.
struct GuestRadioTrack {
  bool valid = false;
  int32_t station = -1;
  int32_t off_index = 3;
  int32_t track_index = -1;
  int32_t hud_station = -1;
  uint32_t station_ptr = 0u;
  uint32_t position_ms = 0u;
  char track_src[16]{};
  char track_key[96]{};
  char hud_title[96]{};
};
bool GetGuestRadioTrack(GuestRadioTrack& out);

// Live 3D PA radio source observed from guest CRadioSystem + 564/+608/+624/+628.
struct GuestRadio3dSource {
  bool valid = false;
  bool active = false;
  float pos[3]{};
  float min_dist = 0.0f;
  float max_dist = 0.0f;
};
bool GetGuestRadio3dSource(GuestRadio3dSource& out);

// Authoritative collision impact observed from TU2 CCollisionAudio (slots 9 & 16).
struct GuestCollisionEvent {
  float pos[3]{};
  float rel_speed_mps = 0.0f;
  uint32_t collision_type = 0u;
  uint8_t is_car_on_car = 0u;
  uint8_t is_break = 0u;
  uint8_t from_slot16 = 0u;
  uint8_t pad = 0u;
};
size_t DrainGuestCollisionEvents(GuestCollisionEvent* out, size_t max_count);
bool IsGuestCollisionAudioHookActive();

// True once CAudioThread has muted guest driving/music categories (0..16, 20)
// while Native Audio is active, leaving retail GameUI/VO/SatNav live.
bool IsGuestVoPassthroughActive();

// Arms or disarms --lavender_audio_dump_wav PCM recording (defaults to true so ad-hoc runs
// capture immediately; fh2_render_test disarms before frame 0 when a script has `audiocapture`).
void SetAudioDumpWavArmed(bool armed);
bool IsAudioDumpWavArmed();

// True when FmodFrameSource is currently in Mode::kNative / kHandingBack (not kGuest fallback).
bool IsFmodOutputInNativeMode();

// Finalizes any active --lavender_audio_dump_wav capture cleanly (patches RIFF/data headers).
void FinalizeAudioDumpWav();

// Latest audio render block stereo RMS (linear 0..1) tapped from FmodFrameSource.
void GetRecentAudioBlockRms(float& out_l, float& out_r);

// Lock-free 10-second (480,000 frames @ 48 kHz) guest/Xenos FMOD stereo float32 ringbuffer
// for paired playtest session audio captures (zero audio-thread blocking).
void SetXenosAudioRingEnabled(bool enabled);
bool IsXenosAudioRingEnabled();
uint32_t CopyRecentXenosPcm(float* out_interleaved_lr, uint32_t max_frames,
                            uint32_t* out_sample_rate);
void ResetXenosAudioRing();

}  // namespace lavender_shift::guest_native

#define LAVENDER_GUEST_NATIVE_JOIN2(a, b) a##b
#define LAVENDER_GUEST_NATIVE_JOIN(a, b) LAVENDER_GUEST_NATIVE_JOIN2(a, b)

// Replaces guest function sub_<hex> with `replacement`. Give the hex digits
// without 0x, e.g. 82448D90, and list the address in the analysis config's
// host_overridden_functions so direct calls reach it too.
#define LAVENDER_GUEST_NATIVE(hex, replacement)                                 \
  static ::lavender_shift::guest_native::Declared LAVENDER_GUEST_NATIVE_JOIN(   \
      lavender_guest_native_declared_, hex){replacement};                       \
  extern "C" REX_FUNC(LAVENDER_GUEST_NATIVE_JOIN(__imp__sub_, hex));            \
  extern "C" REX_FUNC(LAVENDER_GUEST_NATIVE_JOIN(sub_, hex)) {                  \
    ::lavender_shift::guest_native::Dispatch(                                   \
        replacement, &LAVENDER_GUEST_NATIVE_JOIN(__imp__sub_, hex), ctx, base); \
  }
