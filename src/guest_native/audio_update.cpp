// Game audio logic at the console's rate, after Pinyon Shift's
// src/guest_native/audio_update.cpp (its NATIVE_REPLACEMENT_RESEARCH.md NR-1).
//
// The audio thread drains, once per rendered frame, a list of deferred calls
// the game thread posted. Each entry holds a marshalling thunk, the object
// and a copy of the arguments; the thunk makes the virtual call. In FH1 98 %
// of the thread's time is inside four of them, and FH2 has the same four
// (mapped from FH1 base; the thunks use the same vtable slots and argument
// layout, findings: Audio):
//
// - sub_82D404E8 (FH1 82BB9CD8, exact): vtable +88 with the frame time in f1
//   and a block of car state, the car audio model update (sub_82D4ED20);
// - sub_824F81E0 (FH1 8249BE98, byte-identical): vtable +44 with the frame
//   time and a flag, the audio engine update (sub_82516270);
// - sub_824F8310 (FH1 8249BFC8, exact): vtable +52 without a time
//   (sub_82503320);
// - sub_824F8488 (FH1 8249C130, exact): vtable +64 (sub_824FF5E0).
//
// FH1 drains the list once per rendered frame, so above 30 fps these run
// more often than on the console. FH2 drains it about 40-50 times a second
// whatever the frame rate (see Interval below).
// lavender_audio_update_interval N > 1 (2 by default) runs each of them on
// one call in up to N for each object and skips the others, as far as the
// measured drain rate leaves them at 30 Hz or more (so not at 40-50 Hz); the
// timed ones get the skipped calls' time added to their own, so the models'
// smoothing and timers keep their speed. The thunks are generic (any
// object's slot), so a call is skipped only when its object's vtable slot is
// the update named above; any other call through the same thunk always
// runs. The engine update also runs whenever its flag differs from the last
// run's. lavender_audio_update_mask picks the calls (bit 0 car models, 1
// engine update, 2 the +52 call, 3 the +64 call).

#include <array>
#include <atomic>
#include <chrono>
#include <string>
#include <bit>
#include <cstdint>
#include <cstring>

#include <rex/cvar.h>
#include <rex/ppc/context.h>
#include <rex/ppc/func.h>
#include <rex/system/xmemory.h>

#include "audio_mix.h"
#include "diagnostics.h"
#include "native_audio/fh2_audio_l7.h"
#include "guest_native/guest_native.h"

extern "C" REX_FUNC(__imp__sub_824F81E0);
extern "C" REX_FUNC(__imp__sub_82D34798);

REXCVAR_DEFINE_UINT32(lavender_audio_update_interval, 2, "Lavender Shift",
                      "Run the game's per-frame audio updates (car audio models, the audio "
                      "engine update and two others) on up to one frame in N, carrying the "
                      "skipped frames' time, and only as far as they stay at 30 Hz or more "
                      "(NR-1; 1 = every frame)")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_UINT32(lavender_audio_update_mask, 0xF, "Lavender Shift",
                      "Which audio updates lavender_audio_update_interval slows: bit 0 car "
                      "audio models, 1 audio engine update, 2 the +52 update, 3 the +64 update")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_BOOL(lavender_audio_update_log, false, "Lavender Shift",
                    "Log the audio update gates' frame times, intervals and table use every "
                    "10 s")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);

namespace lavender_shift::guest_native {
namespace {

uint8_t* Host(uint8_t* base, uint32_t address) {
  return base + address + rex::memory::detail::PhysicalHostOffset(address);
}
uint32_t Load32(uint8_t* base, uint32_t address) {
  uint32_t value;
  std::memcpy(&value, Host(base, address), sizeof(value));
  return std::byteswap(value);
}
float LoadF32(uint8_t* base, uint32_t address) {
  return std::bit_cast<float>(Load32(base, address));
}
void StoreF32(uint8_t* base, uint32_t address, float value) {
  const uint32_t bits = std::byteswap(std::bit_cast<uint32_t>(value));
  std::memcpy(Host(base, address), &bits, sizeof(bits));
}

struct Command {
  uint32_t slot_offset;  // vtable offset the thunk calls
  uint32_t target;       // the update that slot holds
  bool timed;            // payload +4 holds the frame time
  bool flagged;          // payload +8 holds a flag byte
};
constexpr std::array<Command, 4> kCommands = {{
    {88, 0x82D4ED20u, true, false},
    {44, 0x82516270u, true, true},
    {52, 0x82503320u, false, false},
    {64, 0x824FF5E0u, false, false},
}};

// Only CAudioThread executes the lists.
struct Entry {
  uint32_t object = 0;
  uint32_t command = 0;
  uint32_t skipped = 0;
  float carried = 0.0f;
  uint8_t flag = 0;
};
constexpr size_t kMaxEntries = 64;
struct State {
  std::array<Entry, kMaxEntries> entries{};
  size_t count = 0;
  uint32_t carrying = 0;  // entries with time carried
  float frame_time = 0.0f;  // the last frame time a timed update was given
  double drain_seconds = 0.0;  // mean host time between drains
  std::chrono::steady_clock::time_point last_drain{};
};
State state;
std::atomic<int32_t> g_guest_radio_station{-1};
std::atomic<int32_t> g_guest_radio_off_index{3};
std::atomic<bool> g_guest_vo_passthrough{false};
bool g_last_native_audio_on_thread = false;

bool GuestAddrValid(uint32_t addr) {
  return addr >= 0x00010000u && addr < 0xE0000000u && (addr & 3u) == 0u;
}

// FH2 TU v2 CAudioDynamics has 22 categories across 10 groups (stride 88 bytes
// at dynamics + 8 + group * 88 + cat * 4) and sets category gain via sub_82D34798.
void ApplyGuestCategoryIsolation(const PPCContext& ctx, uint8_t* base, bool mute_driving) {
  const uint32_t dynamics = lavender_shift::audio_mix::MixerAddress();
  if (!GuestAddrValid(dynamics)) return;
  // Categories 0..16 (vehicle/tyre/wind/ambience/music) and 20 (DJModifier) are owned by
  // shift_forzatech_audio.dll; 17=GameUI, 18=VO, 19=SatNav, 21=RallyCoDriver stay retail.
  for (uint32_t cat = 0u; cat < lavender_shift::native_audio::Fh2AudioL7Layout::kCategoryCount;
       ++cat) {
    if (!lavender_shift::native_audio::ShouldIsolateGuestAudioCategory(cat)) continue;
    float gain = 0.0f;
    if (!mute_driving) {
      gain = 1.0f;
      for (uint32_t g = 0u; g < lavender_shift::native_audio::Fh2AudioL7Layout::kGroupCount; ++g) {
        gain *= LoadF32(base, dynamics + lavender_shift::native_audio::Fh2AudioL7Layout::kMatrixBaseOfs +
                                  g * lavender_shift::native_audio::Fh2AudioL7Layout::kGroupStride +
                                  cat * 4u);
      }
      if (!(gain >= 0.0f)) gain = 0.0f;
      if (gain > 1.0f) gain = 1.0f;
    }
    PPCContext sub = ctx;
    sub.r3.u64 = dynamics;
    sub.r4.u64 = cat;
    sub.f1.f64 = double(gain);
    __imp__sub_82D34798(sub, base);
  }
}

// Calls to run one in, so that the updates keep at least the console's
// 30 Hz; never above the cvar. Unlike FH1's, FH2's audio thread does not
// drain once per rendered frame: on the desktop it drained about 40 times a
// second at 50 fps and 50 at 140 fps, and each update gets only the last
// frame's time. So the rate comes from the host time between drains (the
// engine update runs once in each), not from that frame time.
uint32_t Interval() {
  const uint32_t limit = REXCVAR_GET(lavender_audio_update_interval);
  if (limit <= 1 || state.drain_seconds <= 0.0) return 1;
  const uint32_t fit = uint32_t((1.0 / 30.0) / state.drain_seconds);
  return fit < 1 ? 1 : (fit < limit ? fit : limit);
}

// Called on each engine update: a running mean of the time between drains.
void NoteDrain() {
  const auto now = std::chrono::steady_clock::now();
  if (state.last_drain != std::chrono::steady_clock::time_point{}) {
    const double seconds = std::chrono::duration<double>(now - state.last_drain).count();
    if (seconds < 0.5) {
      state.drain_seconds =
          state.drain_seconds <= 0.0 ? seconds : state.drain_seconds * 0.9 + seconds * 0.1;
    }
  }
  state.last_drain = now;
}

Entry* Find(uint32_t command, uint32_t object, bool insert) {
  for (size_t i = 0; i < state.count; ++i) {
    Entry& e = state.entries[i];
    if (e.object == object && e.command == command) return &e;
  }
  if (!insert || state.count == kMaxEntries) return nullptr;
  Entry& e = state.entries[state.count++];
  e = Entry{};
  e.object = object;
  e.command = command;
  e.skipped = ~0u;  // the first call runs
  return &e;
}

void Run(Entry& e, const Command& c, PPCContext& ctx, uint8_t* base) {
  if (c.timed && e.carried != 0.0f) {
    const uint32_t time = ctx.r4.u32 + 4;
    StoreF32(base, time, LoadF32(base, time) + e.carried);
    --state.carrying;
  }
  e.carried = 0.0f;
  e.skipped = 0;
  if (c.flagged) e.flag = *Host(base, ctx.r4.u32 + 8);
}

// lavender_audio_update_log: per command, calls and how often the interval
// let a skip happen, the last frame time and the table's fill.
struct GateLog {
  std::array<uint64_t, 4> calls{}, interval_two{}, full{};
  std::chrono::steady_clock::time_point last{};
} gate_log;

void LogGate(size_t index, uint32_t interval) {
  ++gate_log.calls[index];
  if (interval > 1) ++gate_log.interval_two[index];
  if (state.count == kMaxEntries) ++gate_log.full[index];
  const auto now = std::chrono::steady_clock::now();
  if (gate_log.last == std::chrono::steady_clock::time_point{}) gate_log.last = now;
  if (now - gate_log.last < std::chrono::seconds(10)) return;
  gate_log.last = now;
  std::string calls, two, full;
  for (size_t i = 0; i < 4; ++i) {
    calls += std::to_string(gate_log.calls[i]) + (i < 3 ? "," : "");
    two += std::to_string(gate_log.interval_two[i]) + (i < 3 ? "," : "");
    full += std::to_string(gate_log.full[i]) + (i < 3 ? "," : "");
  }
  diagnostics::RecordEvent("audio.update_rate", {{"calls", calls},
                                                 {"interval_over_1", two},
                                                 {"table_full", full},
                                                 {"entries", std::to_string(state.count)},
                                                 {"frame_time", std::to_string(state.frame_time)},
                                                 {"drain_hz", std::to_string(state.drain_seconds > 0.0
                                                                                 ? 1.0 / state.drain_seconds
                                                                                 : 0.0)}});
  gate_log = GateLog{};
  gate_log.last = now;
}

template <size_t kIndex>
bool Gate(PPCContext& ctx, uint8_t* base) {
  const Command& c = kCommands[kIndex];
  const uint32_t object = ctx.r3.u32;
  if (object == 0) return false;
  const uint32_t table = Load32(base, object);
  if (table == 0 || Load32(base, table + c.slot_offset) != c.target) return false;
  if constexpr (kIndex == 1) {
    if (GuestAddrValid(object)) {
      using Layout = lavender_shift::native_audio::Fh2AudioL7Layout;
      const uint32_t radio_sys = Load32(base, object + Layout::kRadioSystemInAudioMgrOfs);
      if (GuestAddrValid(radio_sys)) {
        const int32_t cur = static_cast<int32_t>(Load32(base, radio_sys + Layout::kRadioCurStationOfs));
        const int32_t off = static_cast<int32_t>(Load32(base, radio_sys + Layout::kRadioOffIndexOfs));
        const int32_t first_3d =
            static_cast<int32_t>(Load32(base, radio_sys + Layout::kRadioFirst3dPaOfs));
        if (cur >= 0 && cur < Layout::kRadioStationCount && off == Layout::kRadioOffIndex &&
            (first_3d == Layout::kRadio3dPaFirst || first_3d == 0)) {
          g_guest_radio_off_index.store(off, std::memory_order_relaxed);
          g_guest_radio_station.store(cur, std::memory_order_release);
        }
      }
    }
  }
  if (c.timed) {
    const float dt = LoadF32(base, ctx.r4.u32 + 4);
    if (dt > 0.0f && dt < 1.0f) state.frame_time = dt;
  }
  if (kIndex == 1) NoteDrain();
  const bool native_audio = IsNativeAudioEngineActive();
  const bool native_toggled = (native_audio != g_last_native_audio_on_thread);
  if (!native_audio && g_last_native_audio_on_thread) {
    for (size_t i = 0; i < state.count; ++i) state.entries[i].skipped = ~0u;
  }
  const uint32_t interval = native_audio ? 8u : Interval();
  if (REXCVAR_GET(lavender_audio_update_log)) LogGate(kIndex, interval);
  const bool on =
      interval > 1 && (native_audio || ((REXCVAR_GET(lavender_audio_update_mask) >> kIndex) & 1));
  if (!on && state.carrying == 0 && !native_toggled) {
    if constexpr (kIndex == 1) {
      if (native_audio) {
        __imp__sub_824F81E0(ctx, base);
        ApplyGuestCategoryIsolation(ctx, base, true);
        g_guest_vo_passthrough.store(true, std::memory_order_release);
        g_last_native_audio_on_thread = true;
        return true;
      }
    }
    return false;
  }
  Entry* e = Find(kIndex, object, on);
  if (e == nullptr) return false;
  const bool flag_changed = c.flagged && *Host(base, ctx.r4.u32 + 8) != e->flag;
  if (on && !flag_changed && !native_toggled && e->skipped + 1 < interval) {
    ++e->skipped;
    if (c.timed) {
      if (e->carried == 0.0f) ++state.carrying;
      e->carried += LoadF32(base, ctx.r4.u32 + 4);
    }
    return true;  // this frame's call waits for the next run
  }
  Run(*e, c, ctx, base);
  if constexpr (kIndex == 1) {
    if (native_audio) {
      __imp__sub_824F81E0(ctx, base);
      ApplyGuestCategoryIsolation(ctx, base, true);
      g_guest_vo_passthrough.store(true, std::memory_order_release);
      g_last_native_audio_on_thread = true;
      return true;
    }
    if (g_last_native_audio_on_thread ||
        g_guest_vo_passthrough.exchange(false, std::memory_order_acq_rel)) {
      g_last_native_audio_on_thread = false;
      __imp__sub_824F81E0(ctx, base);
      ApplyGuestCategoryIsolation(ctx, base, false);
      return true;
    }
  }
  return false;  // the original runs, with the carried time
}

bool Enabled() { return true; }  // Gate decides per call (the interval is hot)

size_t TimedWritten(const PPCContext& ctx, uint8_t* /*base*/, GuestRange* ranges) {
  ranges[0] = {ctx.r4.u32 + 4, 4};
  return 1;
}

#define LAVENDER_AUDIO_REPLACEMENT(var, index, label, address, size, hash, written_fn)   Replacement var = {                                                                    .name = label,                                                                     .guest_address = address,                                                          .guest_code_size = size,                                                           .guest_code_fnv1a = hash,                                                          .returns = kReturnNone,                                                            .enabled = Enabled,                                                                .native = Gate<index>,                                                             .written = written_fn,                                                         };

LAVENDER_AUDIO_REPLACEMENT(car_models_replacement, 0, "audio.update_rate.car_models",
                           0x82D404E8u, 96, 0x75A3AB1F079A3D79ull, TimedWritten)
LAVENDER_AUDIO_REPLACEMENT(engine_replacement, 1, "audio.update_rate.engine", 0x824F81E0u, 24,
                           0x11094E4E9A208668ull, TimedWritten)
LAVENDER_AUDIO_REPLACEMENT(slot52_replacement, 2, "audio.update_rate.slot52", 0x824F8310u, 96,
                           0x6AB853CA669F12ADull, nullptr)
LAVENDER_AUDIO_REPLACEMENT(slot64_replacement, 3, "audio.update_rate.slot64", 0x824F8488u, 96,
                           0x9DD17BD4445C514Bull, nullptr)

#undef LAVENDER_AUDIO_REPLACEMENT

}  // namespace

int32_t GetGuestRadioStation(int32_t* out_off_index) {
  if (out_off_index) *out_off_index = g_guest_radio_off_index.load(std::memory_order_relaxed);
  return g_guest_radio_station.load(std::memory_order_acquire);
}

bool IsGuestVoPassthroughActive() {
  return g_guest_vo_passthrough.load(std::memory_order_acquire);
}

}  // namespace lavender_shift::guest_native

LAVENDER_GUEST_NATIVE(82D404E8, ::lavender_shift::guest_native::car_models_replacement)
LAVENDER_GUEST_NATIVE(824F81E0, ::lavender_shift::guest_native::engine_replacement)
LAVENDER_GUEST_NATIVE(824F8310, ::lavender_shift::guest_native::slot52_replacement)
LAVENDER_GUEST_NATIVE(824F8488, ::lavender_shift::guest_native::slot64_replacement)
