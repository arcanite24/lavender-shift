#include "oracle_trace.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <string_view>

#include <fmt/format.h>
#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/system/kernel_state.h>
#include <rex/system/thread_state.h>

#include "audio_mix.h"
#include "guest_memory.h"
#include "render_settings.h"
#include "trainer.h"

REXCVAR_DEFINE_STRING(lavender_oracle_trace, "", "Lavender Shift",
                      "Diagnostic: write white-box runtime telemetry and guest file-open events "
                      "as JSONL to this path (empty = off)")
    .lifecycle(rex::cvar::Lifecycle::kRequiresRestart);
REXCVAR_DEFINE_UINT32(lavender_oracle_trace_interval, 1, "Lavender Shift",
                      "Emit a sim_tick record every N simulation steps when lavender_oracle_trace "
                      "is set (1 = every step)")
    .range(1u, 60u)
    .lifecycle(rex::cvar::Lifecycle::kHotReload);

namespace lavender_shift::oracle_trace {
namespace {

using namespace lavender_shift::guest;
using Clock = std::chrono::steady_clock;

// Confirmed FH2 TU v2 addresses & offsets (matching config/fh2-symbols.toml & classes.json).
constexpr uint32_t kGame = 0x83422224u;
constexpr uint32_t kWorldOf = 0x8248F578u;
constexpr uint32_t kPlayerSlot = 0x8249BE10u;
constexpr uint32_t kCameraCount = 0x82496CF0u;
constexpr uint32_t kCameraController = 0x82496D20u;

constexpr uint32_t kWorldSession = 124u;
constexpr uint32_t kWorldCarsBegin = 128u;
constexpr uint32_t kWorldCarsEnd = 132u;
constexpr uint32_t kWorldTimeOfDay = 232u;
constexpr uint32_t kSessionGameMode = 56u;
constexpr uint32_t kTimeOfDaySeconds = 10488u;
constexpr uint32_t kTimeOfDayScriptHold = 10505u;

constexpr uint32_t kControllerView = 8u;
constexpr uint32_t kControllerActiveCamera = 20u;
constexpr uint32_t kControllerViewMatrix = 0xF0u;
constexpr uint32_t kControllerFovRad = 0x130u;
constexpr uint32_t kCameraEye = 0xD0u;
constexpr uint32_t kCameraLook = 0xE0u;
constexpr uint32_t kCameraHeight = 268u;
constexpr uint32_t kCameraRadius = 276u;

// CCar -> ICarDynamics (0x2D90) and CCarDynamics base (dyn - 0xAD0).
constexpr uint32_t kCarDynamicsInterface = 0x2D90u;
constexpr uint32_t kDynamicsToBody = 0xAD0u;
constexpr uint32_t kDynEngineSpeed = 324u;   // f32 rad/s
constexpr uint32_t kDynGear = 2240u;         // u8: 0 reverse, 1-8, 9 neutral
constexpr uint32_t kDynSpeed = 3128u;        // f32 m/s
constexpr uint32_t kDynControls = 3904u;     // f32 gas, brake, steer, clutch, handbrake
constexpr uint32_t kDynWheels = 3936u;       // 4 x 1024-byte blocks
constexpr uint32_t kDynWheelStride = 1024u;
constexpr uint32_t kDynWheelContact = 796u;  // u8
constexpr uint32_t kBodyForward = 0x90u;
constexpr uint32_t kBodyLocalPos = 0xB0u;
constexpr uint32_t kBodyVelocity = 0xC0u;
constexpr uint32_t kBodyWorldPos = 0x4EA0u;
constexpr double kRadPerSecToRpm = 60.0 / (2.0 * 3.14159265358979323846);

std::mutex g_mutex;
std::ofstream g_out;
bool g_initialized = false;
bool g_active = false;
Clock::time_point g_t0{};
std::atomic<uint64_t> g_sim_steps{0};
uint64_t g_lines_written = 0;

std::string JsonEscape(std::string_view value) {
  std::string out;
  out.reserve(value.size() + 8);
  constexpr char hex[] = "0123456789ABCDEF";
  for (const unsigned char c : value) {
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if (c < 0x20) {
          out += "\\u00";
          out += hex[c >> 4];
          out += hex[c & 0x0F];
        } else {
          out += char(c);
        }
    }
  }
  return out;
}

double ElapsedMs() {
  if (g_t0 == Clock::time_point{}) g_t0 = Clock::now();
  return std::chrono::duration<double, std::milli>(Clock::now() - g_t0).count();
}

void EnsureOpenLocked() {
  if (g_initialized) return;
  g_initialized = true;
  const std::string path_str = REXCVAR_GET(lavender_oracle_trace);
  if (path_str.empty()) return;
  g_t0 = Clock::now();
  std::filesystem::path p(path_str);
  std::error_code ec;
  if (p.has_parent_path()) std::filesystem::create_directories(p.parent_path(), ec);
  g_out.open(p, std::ios::out | std::ios::trunc);
  if (g_out.is_open()) {
    g_active = true;
    REXLOG_INFO("Oracle trace writing to {}", p.string());
  } else {
    REXLOG_WARN("Oracle trace failed to open {}", p.string());
  }
}

void WriteLineLocked(std::string_view line, bool force_flush = false) {
  if (!g_active || !g_out.is_open()) return;
  g_out.write(line.data(), std::streamsize(line.size()));
  g_out.put('\n');
  ++g_lines_written;
  if (force_flush || (g_lines_written % 30u) == 0u) g_out.flush();
}

uint32_t Pointer(uint32_t field, uint32_t size) {
  if (!Readable(field, 4)) return 0;
  const uint32_t value = LoadU32(field);
  return value && Readable(value, size) ? value : 0;
}

uint32_t Call(uint32_t address, uint32_t a0, uint32_t a1 = 0) {
  auto* kernel_state = rex::system::kernel_state();
  if (!kernel_state || !kernel_state->function_dispatcher()->GetFunction(address)) return 0;
  uint64_t args[6] = {a0, a1, 0, 0, 0, 0};
  return uint32_t(kernel_state->function_dispatcher()->ExecuteTrap(
      rex::runtime::ThreadState::Get(), address, args, 6));
}

float SafeF32(uint32_t address, float fallback = 0.0f) {
  if (!Readable(address, 4)) return fallback;
  const float v = LoadF32(address);
  return std::isfinite(v) ? v : fallback;
}

std::string FormatVec3(uint32_t base) {
  return fmt::format("[{:.4f},{:.4f},{:.4f}]", SafeF32(base), SafeF32(base + 4), SafeF32(base + 8));
}

}  // namespace

bool Enabled() {
  if (!g_initialized) {
    std::lock_guard lock(g_mutex);
    EnsureOpenLocked();
  }
  return g_active;
}

void NoteFileOpen(std::string_view guest_path) {
  if (guest_path.empty()) return;
  std::lock_guard lock(g_mutex);
  EnsureOpenLocked();
  if (!g_active) return;
  const std::string line = fmt::format("{{\"event\":\"file_open\",\"t_ms\":{:.1f},\"path\":\"{}\"}}",
                                       ElapsedMs(), JsonEscape(guest_path));
  WriteLineLocked(line, true);
}

void NoteLoadingScreen(float minimum_seconds) {
  std::lock_guard lock(g_mutex);
  EnsureOpenLocked();
  if (!g_active) return;
  const float sec = std::isfinite(minimum_seconds) ? minimum_seconds : 0.0f;
  const std::string line =
      fmt::format("{{\"event\":\"loading_screen\",\"t_ms\":{:.1f},\"min_s\":{:.2f}}}",
                  ElapsedMs(), sec);
  WriteLineLocked(line, true);
}

void OnSimulationStep(double delta_seconds) {
  if (!Enabled()) return;
  const uint64_t step = g_sim_steps.fetch_add(1, std::memory_order_relaxed) + 1;
  const uint32_t interval = std::max(1u, REXCVAR_GET(lavender_oracle_trace_interval));
  if ((step % interval) != 0u) return;

  const uint32_t game = Pointer(kGame, 8);
  const uint32_t where = game ? Call(kWorldOf, game, 0) : 0;
  const uint32_t world = where ? Pointer(where, 240) : render_settings::World();
  const uint32_t session = world ? Pointer(world + kWorldSession, 64) : 0;
  const int32_t game_mode = session ? int32_t(LoadU32(session + kSessionGameMode)) : -1;

  double tod_s = -1.0;
  int tod_hold = -1;
  if (world && Readable(world + kWorldTimeOfDay, 4)) {
    const uint32_t clock = LoadU32(world + kWorldTimeOfDay);
    if (clock && Readable(clock + kTimeOfDaySeconds, 20)) {
      const float s = SafeF32(clock + kTimeOfDaySeconds, -1.0f);
      if (s >= 0.0f && s <= 86400.0f) tod_s = s;
      tod_hold = int(LoadU8(clock + kTimeOfDayScriptHold));
    }
  }

  const auto credits_opt = trainer::Credits();
  const int64_t credits = credits_opt ? int64_t(*credits_opt) : -1;

  std::array<int32_t, 9> snaps{};
  snaps.fill(-1);
  const bool has_snaps = audio_mix::CurrentSnapshots(snaps);

  int32_t cam_view = -1;
  float cam_fov_rad = 0.0f;
  float cam_height = 0.0f;
  float cam_radius = 0.0f;
  std::string cam_eye = "null";
  std::string cam_look = "null";
  if (world) {
    const uint32_t cam_count = Call(kCameraCount, world, 0);
    if (cam_count > 0) {
      const uint32_t controller = Call(kCameraController, world, 0);
      if (controller && Readable(controller, 0x134)) {
        cam_view = int32_t(LoadU32(controller + kControllerView));
        cam_fov_rad = SafeF32(controller + kControllerFovRad, 0.0f);
        const uint32_t active_cam = Pointer(controller + kControllerActiveCamera, 320);
        if (active_cam) {
          cam_eye = FormatVec3(active_cam + kCameraEye);
          cam_look = FormatVec3(active_cam + kCameraLook);
          cam_height = SafeF32(active_cam + kCameraHeight, 0.0f);
          cam_radius = SafeF32(active_cam + kCameraRadius, 0.0f);
        }
      }
    }
  }

  uint32_t car_count = 0;
  std::string player_json = "null";
  if (world && Readable(world + kWorldCarsBegin, 8)) {
    const uint32_t begin = LoadU32(world + kWorldCarsBegin);
    const uint32_t end = LoadU32(world + kWorldCarsEnd);
    if (end >= begin && (end - begin) <= 4u * 64u) car_count = (end - begin) / 4u;
  }
  if (world) {
    const uint32_t slot = Call(kPlayerSlot, world, 0);
    const uint32_t car = slot ? Pointer(slot, kCarDynamicsInterface + 4) : 0;
    const uint32_t dyn = car ? Pointer(car + kCarDynamicsInterface, kDynWheels + 4 * kDynWheelStride) : 0;
    if (dyn && dyn > kDynamicsToBody) {
      const uint32_t body = dyn - kDynamicsToBody;
      const uint8_t raw_gear = Readable(dyn + kDynGear, 1) ? LoadU8(dyn + kDynGear) : 9u;
      const int gear = raw_gear == 0u ? -1 : (raw_gear >= 9u ? 0 : int(raw_gear));
      const float speed_mps = SafeF32(dyn + kDynSpeed, 0.0f);
      const double rpm = double(SafeF32(dyn + kDynEngineSpeed, 0.0f)) * kRadPerSecToRpm;
      const float gas = SafeF32(dyn + kDynControls + 0, 0.0f);
      const float brake = SafeF32(dyn + kDynControls + 4, 0.0f);
      const float steer = SafeF32(dyn + kDynControls + 8, 0.0f);
      const float handbrake = SafeF32(dyn + kDynControls + 16, 0.0f);
      std::array<int, 4> wc{0, 0, 0, 0};
      for (uint32_t w = 0; w < 4; ++w) {
        const uint32_t addr = dyn + kDynWheels + w * kDynWheelStride + kDynWheelContact;
        if (Readable(addr, 1)) wc[w] = int(LoadU8(addr));
      }
      const std::string pos_world =
          Readable(body + kBodyWorldPos, 12) ? FormatVec3(body + kBodyWorldPos) : "null";
      const std::string pos_local =
          Readable(body + kBodyLocalPos, 12) ? FormatVec3(body + kBodyLocalPos) : "null";
      const std::string fwd =
          Readable(body + kBodyForward, 12) ? FormatVec3(body + kBodyForward) : "null";
      const std::string vel =
          Readable(body + kBodyVelocity, 12) ? FormatVec3(body + kBodyVelocity) : "null";
      player_json = fmt::format(
          "{{\"pos\":{},\"pos_local\":{},\"fwd\":{},\"vel\":{},\"speed_mps\":{:.4f},"
          "\"rpm\":{:.1f},\"gear\":{},\"gas\":{:.3f},\"brake\":{:.3f},\"steer\":{:.4f},"
          "\"handbrake\":{:.3f},\"wheel_contact\":[{},{},{},{}]}}",
          pos_world, pos_local, fwd, vel, speed_mps, rpm, gear, gas, brake, steer, handbrake,
          wc[0], wc[1], wc[2], wc[3]);
    }
  }

  std::string snaps_json = "null";
  if (has_snaps) {
    snaps_json = fmt::format("[{},{},{},{},{},{},{},{},{}]", snaps[0], snaps[1], snaps[2],
                             snaps[3], snaps[4], snaps[5], snaps[6], snaps[7], snaps[8]);
  }

  std::lock_guard lock(g_mutex);
  const std::string line = fmt::format(
      "{{\"event\":\"sim_tick\",\"t_ms\":{:.1f},\"step\":{},\"dt\":{:.5f},"
      "\"mode\":{},\"tod_s\":{:.2f},\"tod_hold\":{},\"credits\":{},\"car_count\":{},"
      "\"cam\":{{\"view\":{},\"fov_rad\":{:.5f},\"height\":{:.3f},\"radius\":{:.3f},"
      "\"eye\":{},\"look\":{}}},\"audio_snaps\":{},\"player\":{}}}",
      ElapsedMs(), step, delta_seconds, game_mode, tod_s, tod_hold, credits, car_count,
      cam_view, cam_fov_rad, cam_height, cam_radius, cam_eye, cam_look, snaps_json, player_json);
  WriteLineLocked(line);
}

void Shutdown() {
  std::lock_guard lock(g_mutex);
  if (g_out.is_open()) {
    g_out.flush();
    g_out.close();
  }
  g_active = false;
}

}  // namespace lavender_shift::oracle_trace
