#include "oracle_trace.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>

#include <fmt/format.h>
#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/ppc/context.h>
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
// TU2 82EA9B30 counts these four bytes. 82EB8C50 sets wheel+800 on
// contact and 82EBDCE0 uses the flag before reading wheel+336.
constexpr uint32_t kDynWheels = 3936u;
constexpr uint32_t kDynWheelStride = 1040u;
constexpr uint32_t kDynWheelContact = 800u;
// TU2 82ED2A38 dispatches on the word, then calls 82EA9A88 for the light byte.
constexpr uint32_t kStepPath = 2756u;
constexpr uint32_t kLightStep = 20584u;
constexpr uint32_t kControlMode = 15400u;
constexpr uint32_t kBodyForward = 0x90u;
constexpr uint32_t kBodyLocalPos = 0xB0u;
constexpr uint32_t kBodyVelocity = 0xC0u;
constexpr uint32_t kBodyWorldPos = 20192u;  // candidate only, 82ECE178 and 82EC4468
constexpr double kRadPerSecToRpm = 60.0 / (2.0 * 3.14159265358979323846);

std::mutex g_mutex;
std::ofstream g_out;
std::atomic<bool> g_initialized{false};
std::atomic<bool> g_active{false};
Clock::time_point g_t0{};
std::atomic<uint64_t> g_sim_steps{0};
uint64_t g_lines_written = 0;
uint64_t g_samples = 0;

struct WheelSamples {
  std::array<uint32_t, 4> tested{};
  std::array<uint32_t, 4> accepted{};
  std::array<int32_t, 4> last_slot{-1, -1, -1, -1};
  std::array<int64_t, 4> last_accept_qpc_ns{};
};

struct RecoverySamples {
  uint32_t checks = 0, falls = 0, requests = 0, placements = 0;
  uint32_t waypoint = 0, distance = 0, slow = 0, inverted = 0;
};

struct ActiveTile {
  uint32_t manager, slot, payload, count, index;
};

std::map<uint32_t, ActiveTile> g_faces;

// Summarize only calls since the previous sample, keyed by the object seen at
// the original branch, including multiple updates between simulation ticks.
std::unordered_map<uint32_t, WheelSamples> g_wheels;
std::unordered_map<uint32_t, RecoverySamples> g_recovery;
uint64_t g_wheel_calls = 0, g_recovery_calls = 0;

int64_t TimestampNs() {
  // MSVC steady_clock uses QPC, as does the external input recorder.
  return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count();
}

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
  const std::string path_str = REXCVAR_GET(lavender_oracle_trace);
  if (path_str.empty()) {
    g_initialized = true;
    return;
  }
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
  g_initialized = true;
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
  if (!Readable(base, 12)) return "null";
  const float x = LoadF32(base), y = LoadF32(base + 4), z = LoadF32(base + 8);
  if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) return "null";
  return fmt::format("[{:.4f},{:.4f},{:.4f}]", x, y, z);
}

// State 3 is required: memory may be allocated before the streaming read
// finishes. Only use the final face array, after 82E9B9A0 relocates it.
void TraceTile(const char* action, uint32_t manager, uint32_t slot, int expected) {
  if (!g_active || !Readable(manager, 120) || LoadU32(manager) != 0x822455D0 || !Readable(slot, 24)) return;
  const uint32_t base = LoadU32(manager + 84), n = LoadU32(manager + 80);
  if (slot < base || (slot - base) % 24 || (slot - base) / 24 >= n) return;
  const uint32_t index = (slot - base) / 24;
  const uint32_t status = Pointer(slot + 20, 12);
  if (!status) return;
  const uint32_t state = LoadU32(status + 8);
  const uint32_t payload = Pointer(slot, 128);
  std::lock_guard lock(g_mutex);
  if (expected == 0 || expected == 3) {
    std::erase_if(g_faces, [slot](const auto& entry) { return entry.second.slot == slot; });
  }
  uint32_t count = 0;
  if (expected == 3 && state == 3 && payload) {
    const uint32_t faces = LoadU32(payload + 12);
    const uint32_t size = LoadU32(slot + 16);
    const uint32_t entries = LoadU32(payload + 4);
    if (faces && entries && entries <= size / 32 && Readable(faces, entries * 32)) {
      count = entries;
      g_faces[faces] = {manager, slot, payload, count, index};
    }
  }
  WriteLineLocked(fmt::format(
      "{{\"event\":\"fiz\",\"qpc_ns\":{},\"action\":\"{}\",\"index\":{},\"state\":{},"
      "\"references\":{},\"resident_count\":{},\"route_selector\":{},\"faces\":{},"
      "\"tile_key\":{},\"grid_key\":{},\"payload_size\":{}}}",
      TimestampNs(), action, index, state, LoadU32(status), LoadU32(manager + 108),
      LoadU32(manager + 116), count, LoadU32(slot + 4), LoadU32(slot + 8), LoadU32(slot + 16)));
}

int32_t SupportingTile(uint32_t body, uint32_t face) {
  auto it = g_faces.upper_bound(face);
  if (it == g_faces.begin()) return -1;
  --it;
  const auto& tile = it->second;
  const uint32_t offset = face - it->first;
  if (offset % 32 || offset / 32 >= tile.count) return -1;
  const uint32_t world = Pointer(body + 0x170, 48);
  if (!world || LoadU32(world + 40) != tile.manager || !Readable(tile.slot, 24) ||
      LoadU32(tile.slot) != tile.payload) return -1;
  const uint32_t status = Pointer(tile.slot + 20, 12);
  return status && LoadU32(status + 8) == 3 ? int32_t(tile.index) : -1;
}

std::string Checkpoints(uint32_t car) {
  // TU2 82536EE4 calls 82535C10. The tracker advances +36 after the
  // crossing test, separately from the AI controller's route waypoint.
  const uint32_t tracker = Pointer(car + 0x2DE0, 128);
  if (!tracker || LoadU32(tracker + 16) != car) return "null";
  const uint32_t begin = LoadU32(tracker + 20), end = LoadU32(tracker + 24);
  if (end <= begin || (end - begin) % 144 || !Readable(begin, end - begin)) return "null";
  return fmt::format("{{\"count\":{},\"cursor\":{},\"wraps\":{},\"cyclic\":{}}}",
                     (end - begin) / 144, int32_t(LoadU32(tracker + 36)), LoadU32(tracker + 48),
                     LoadU8(tracker + 44));
}

// TU2 827432B0 follows the current scene to the registry. 8257A3D0
// allocates its table from the shared type count, not a vector end pointer.
struct ComponentRegistry {
  uint32_t registry = 0;
  uint32_t slots = 0;
  uint32_t count = 0;
};

ComponentRegistry CurrentRegistry(uint32_t game) {
  constexpr uint32_t kTypeCount = 0x83424B54;
  if (!game || !Readable(kTypeCount, 4)) return {};
  const uint32_t scene = Pointer(game + 4, 0x78);
  const uint32_t registry = scene ? Pointer(scene + 0x74, 4) : 0;
  const uint32_t count = LoadU32(kTypeCount);
  if (!registry || !count || count > 0x3FFFFFFF) return {};
  const uint32_t slots = Pointer(registry, count * 4);
  if (!slots || slots % 4) return {};
  return {registry, slots, count};
}

struct ComponentSample {
  uint32_t object;
  const char* status;
};

ComponentSample FindComponent(const ComponentRegistry& table, uint32_t key, uint32_t vtable,
                              uint32_t backlink, uint32_t size) {
  if (!table.slots) return {0, "no_registry"};
  if (!Readable(key, 4)) return {0, "unreadable_index"};
  const uint32_t index = LoadU32(key);
  if (index >= table.count) return {0, "invalid_index"};
  const uint32_t field = table.slots + 4 * index;
  if (!Readable(field, 4)) return {0, "unreadable_slot"};
  const uint32_t value = LoadU32(field);
  if (!value) return {0, "absent"};
  if (value % 4 || !Readable(value, size)) return {0, "unreadable_component"};
  if (LoadU32(value) != vtable || LoadU32(value + backlink) != table.registry) return {0, "mismatch"};
  return {value, "sampled"};
}

std::string CareerJson(const ComponentRegistry& table) {
  // CCareerComponent registers at 8275B050. The result writer 827580B0
  // uses event and bucket together, independently of the race result key.
  const auto [object, status] = FindComponent(table, 0x83446798, 0x82049164, 4, 0x28);
  if (!object) return fmt::format("{{\"status\":\"{}\"}}", status);
  return fmt::format(
      "{{\"status\":\"{}\",\"event_id\":{},\"race_id\":{},\"car_bucket\":{},"
      "\"finish_gate\":{},\"place\":{},\"sponsor_deal_complete\":{}}}",
      status, LoadU32(object + 0xC), LoadU32(object + 8), LoadU32(object + 0x14),
      LoadU8(object + 0x24), LoadU8(object + 0x26), LoadU8(object + 0x27));
}

std::string RaceRewardsJson(const ComponentRegistry& table) {
  // 825929C8 registers RaceEventRewardsComponent and binds its race row.
  // These fields feed the reward check. No database write is implied.
  const auto [object, status] = FindComponent(table, 0x8342A680, 0x82020F5C, 0xC8, 0x258);
  if (!object) return fmt::format("{{\"status\":\"{}\"}}", status);
  const uint32_t row = Pointer(object + 0x254, 0x64);
  std::string reward = "null";
  if (row && row % 4 == 0) {
    reward = fmt::format(
        "{{\"event_id\":{},\"race_id\":{},\"car_id\":{},\"min_finish_place\":{},\"car_bucket\":{}}}",
        LoadU32(row + 0x2C), LoadU32(row + 0x24), LoadU32(row + 0x4C), LoadU32(row + 0x58),
        LoadU32(row + 0x60));
  }
  return fmt::format(
      "{{\"status\":\"{}\",\"event_id\":{},\"race_id\":{},\"place\":{},\"car_reward\":{}}}",
      status, LoadU32(object + 0xD0), LoadU32(object + 0xD4), LoadU32(object + 0x218), reward);
}

std::string AudioSnapshotsJson() {
  std::array<int32_t, 9> snaps{};
  snaps.fill(-1);
  if (!audio_mix::CurrentSnapshots(snaps)) return "null";
  return fmt::format("[{},{},{},{},{},{},{},{},{}]", snaps[0], snaps[1], snaps[2], snaps[3], snaps[4],
                     snaps[5], snaps[6], snaps[7], snaps[8]);
}

std::string ProbeJson(uint32_t car, uint32_t body) {
  const auto& wheels = g_wheels[body];
  const auto& t = wheels.tested;
  const auto& a = wheels.accepted;
  const auto& qpc = wheels.last_accept_qpc_ns;
  std::string ai_json = "null";
  // Validate both interfaces and the driver's reverse link before using this
  // layout. The AI waypoint is not the championship checkpoint.
  const uint32_t ai = Pointer(car + 15392, 0x590);
  if (ai && LoadU32(ai) == 0x820022A4 && LoadU32(ai + 4) == 0x82001E84) {
    const uint32_t driver = Pointer(ai + 0x4A4, 0x1B0);
    if (driver && LoadU32(driver) == 0x82146E20 && LoadU32(driver + 0x18) == 0x82146DF8 &&
        LoadU32(driver + 0x1C) == ai) {
      const auto& checks = g_recovery[driver];
      ai_json = fmt::format(
          "{{\"waypoint\":{},\"pos\":{},\"velocity\":{},\"checks\":{},\"fall_branch\":{},"
          "\"requests\":{},\"latch\":{},\"pending\":{},"
          "\"waypoint_branch\":{},\"distance_branch\":{},\"slow_branch\":{},\"inverted_branch\":{}}}",
          int32_t(LoadU32(ai + 0x3D8)), FormatVec3(ai + 0x3C0), FormatVec3(ai + 0x3A0),
          checks.checks, checks.falls, g_recovery[ai].requests, LoadU8(driver + 0x170), LoadU8(ai + 0x539),
          checks.waypoint, checks.distance, checks.slow, checks.inverted);
    }
  }
  return fmt::format(
      "{{\"wheel_tests\":[{},{},{},{}],\"wheel_accepted\":[{},{},{},{}],"
      "\"last_slot\":[{},{},{},{}],\"last_accept_qpc_ns\":[{},{},{},{}],"
      "\"ai\":{},\"placements\":{},\"checkpoints\":{}}}",
      t[0], t[1], t[2], t[3], a[0], a[1], a[2], a[3],
      wheels.last_slot[0], wheels.last_slot[1], wheels.last_slot[2], wheels.last_slot[3],
      qpc[0], qpc[1], qpc[2], qpc[3],
      ai_json, g_recovery[car].placements, Checkpoints(car));
}

// A lifetime lasts only while the same car and dynamics remain in consecutive
// observed vectors. Never use a vector index as an identity across frames.
std::string CarVector(uint32_t world, uint32_t player, uint32_t count) {
  static uint32_t last_world = 0;
  static uint64_t serial = 0;
  static std::unordered_map<uint64_t, uint64_t> previous;
  if (last_world != world) previous.clear();
  last_world = world;
  std::unordered_map<uint64_t, uint64_t> active;
  std::string result = "[";
  const uint32_t begin = count ? LoadU32(world + kWorldCarsBegin) : 0;
  if (count && !Readable(begin, count * 4)) {
    previous.clear();
    return "null";
  }
  for (uint32_t i = 0; i < count; ++i) {
    if (i) result += ',';
    const uint32_t car = Pointer(begin + 4 * i, kControlMode + 4);
    const uint32_t dyn = car ? Pointer(car + kCarDynamicsInterface, kDynWheels + 4 * kDynWheelStride) : 0;
    if (dyn <= kDynamicsToBody || !Readable(dyn - kDynamicsToBody, kLightStep + 1)) {
      result += "null";
      continue;
    }
    const uint32_t body = dyn - kDynamicsToBody;
    const uint64_t key = uint64_t(car) << 32 | dyn;
    const auto existing = previous.find(key);
    const auto id = existing == previous.end() ? ++serial : existing->second;
    active.emplace(key, id);
    const uint32_t path = LoadU32(body + kStepPath);
    const uint8_t light = LoadU8(body + kLightStep);
    std::array<int, 4> flags{};
    for (uint32_t w = 0; w < 4; ++w)
      flags[w] = LoadU8(dyn + kDynWheels + w * kDynWheelStride + kDynWheelContact);
    result += fmt::format(
        "{{\"id\":{},\"slot\":{},\"is_player\":{},\"control_mode\":{},\"path_word\":{},"
        "\"light_byte\":{},\"step_branch\":\"{}\",\"pos_local\":{},\"pos_raw\":{},\"vel\":{},"
        "\"wheel_contact\":[{},{},{},{}],\"probes\":{}}}",
        id, i, player ? (car == player ? "true" : "false") : "null", LoadU32(car + kControlMode), path,
        light, !path ? "full" : light ? "light" : "skip", FormatVec3(body + kBodyLocalPos),
        FormatVec3(body + kBodyWorldPos), FormatVec3(body + kBodyVelocity),
        flags[0], flags[1], flags[2], flags[3], ProbeJson(car, body));
  }
  previous.swap(active);
  return result + ']';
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
  const std::string line = fmt::format("{{\"event\":\"file_open\",\"t_ms\":{:.1f},\"qpc_ns\":{},\"path\":\"{}\"}}",
                                       ElapsedMs(), TimestampNs(), JsonEscape(guest_path));
  WriteLineLocked(line, true);
}

void NoteLoadingScreen(float minimum_seconds) {
  std::lock_guard lock(g_mutex);
  EnsureOpenLocked();
  if (!g_active) return;
  const float sec = std::isfinite(minimum_seconds) ? minimum_seconds : 0.0f;
  const std::string line =
      fmt::format("{{\"event\":\"loading_screen\",\"t_ms\":{:.1f},\"qpc_ns\":{},\"min_s\":{:.2f}}}",
                  ElapsedMs(), TimestampNs(), sec);
  WriteLineLocked(line, true);
}

void OnSimulationStep(double delta_seconds) {
  if (!Enabled()) return;
  const uint64_t step = g_sim_steps.fetch_add(1, std::memory_order_relaxed) + 1;
  const uint32_t interval = std::max(1u, REXCVAR_GET(lavender_oracle_trace_interval));
  if ((step % interval) != 0u) return;
  const auto timestamp = TimestampNs();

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

  const auto snaps_json = AudioSnapshotsJson();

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
  uint32_t player_car = 0;
  std::string player_json = "null";
  if (world && Readable(world + kWorldCarsBegin, 8)) {
    const uint32_t begin = LoadU32(world + kWorldCarsBegin);
    const uint32_t end = LoadU32(world + kWorldCarsEnd);
    if (end >= begin && (end - begin) <= 4u * 64u && (end - begin) % 4u == 0) car_count = (end - begin) / 4u;
  }
  if (world) {
    const uint32_t slot = Call(kPlayerSlot, world, 0);
    const uint32_t car = slot ? Pointer(slot, kCarDynamicsInterface + 4) : 0;
    player_car = car;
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
          "{{\"pos_raw\":{},\"pos_local\":{},\"fwd\":{},\"vel\":{},\"speed_mps\":{:.4f},"
          "\"rpm\":{:.1f},\"gear\":{},\"gas\":{:.3f},\"brake\":{:.3f},\"steer\":{:.4f},"
          "\"handbrake\":{:.3f},\"wheel_contact\":[{},{},{},{}]}}",
          pos_world, pos_local, fwd, vel, speed_mps, rpm, gear, gas, brake, steer, handbrake,
          wc[0], wc[1], wc[2], wc[3]);
    }
  }

  const auto registry = CurrentRegistry(game);
  const auto career = CareerJson(registry);
  const auto race_rewards = RaceRewardsJson(registry);
  std::lock_guard lock(g_mutex);
  const auto probes_until = TimestampNs();
  const std::string line = fmt::format(
      "{{\"event\":\"sim_tick\",\"t_ms\":{:.1f},\"step\":{},\"dt\":{:.5f},"
      "\"qpc_ns\":{},\"sample_seq\":{},"
      "\"mode\":{},\"tod_s\":{:.2f},\"tod_hold\":{},\"credits\":{},\"car_count\":{},"
      "\"cam\":{{\"view\":{},\"fov_rad\":{:.5f},\"height\":{:.3f},\"radius\":{:.3f},"
      "\"eye\":{},\"look\":{}}},\"audio_snaps\":{},\"player\":{},\"vehicles\":{},"
      "\"career\":{},\"race_rewards\":{},\"probes_until_qpc_ns\":{},"
      "\"observed_entries\":{{\"82EB8C50\":{},\"82D0AAD8\":{}}}}}",
      ElapsedMs(), step, delta_seconds, timestamp, g_samples++, game_mode, tod_s, tod_hold, credits, car_count,
      cam_view, cam_fov_rad, cam_height, cam_radius, cam_eye, cam_look, snaps_json, player_json,
      CarVector(world, player_car, car_count), career, race_rewards, probes_until, g_wheel_calls, g_recovery_calls);
  g_wheels.clear();
  g_recovery.clear();
  WriteLineLocked(line, true);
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

// RexGlue calls these with live registers. All callbacks are passive.
void LavenderTraceWheelTest(PPCRegister& body, PPCRegister& index) {
  using namespace lavender_shift::oracle_trace;
  if (!g_active || index.u32 >= 4) return;
  std::lock_guard lock(g_mutex);
  ++g_wheel_calls;
  ++g_wheels[body.u32].tested[index.u32];
}

void LavenderTraceWheelAccepted(PPCRegister& body, PPCRegister& wheel, PPCRegister& face) {
  using namespace lavender_shift::oracle_trace;
  if (!g_active) return;
  const uint32_t offset = wheel.u32 - body.u32 - kDynamicsToBody - kDynWheels;
  if (offset % kDynWheelStride || offset / kDynWheelStride >= 4) return;
  std::lock_guard lock(g_mutex);
  const auto index = offset / kDynWheelStride;
  auto& samples = g_wheels[body.u32];
  samples.last_accept_qpc_ns[index] = TimestampNs();
  ++samples.accepted[index];
  samples.last_slot[index] = SupportingTile(body.u32, face.u32);
}

void LavenderTraceFizAcquire(PPCRegister& index) {
  using namespace lavender_shift::oracle_trace;
  if (!g_active) return;
  std::lock_guard lock(g_mutex);
  WriteLineLocked(fmt::format("{{\"event\":\"fiz\",\"qpc_ns\":{},\"action\":\"acquire\",\"index\":{}}}",
                              TimestampNs(), index.u32));
}

void LavenderTraceFizRelease(PPCRegister& index) {
  using namespace lavender_shift::oracle_trace;
  if (!g_active) return;
  std::lock_guard lock(g_mutex);
  WriteLineLocked(fmt::format("{{\"event\":\"fiz\",\"qpc_ns\":{},\"action\":\"release\",\"index\":{}}}",
                              TimestampNs(), index.u32));
}

void LavenderTraceFizAttach(PPCRegister& manager, PPCRegister& slot) {
  lavender_shift::oracle_trace::TraceTile("commit", manager.u32, slot.u32, 3);
}

void LavenderTraceFizDetach(PPCRegister& manager, PPCRegister& slot) {
  lavender_shift::oracle_trace::TraceTile("evict", manager.u32, slot.u32, 0);
}

void LavenderTraceFizSubmit(PPCRegister& manager, PPCRegister& slot) {
  lavender_shift::oracle_trace::TraceTile("submit", manager.u32, slot.u32, 1);
}

void LavenderTraceRecoveryCheck(PPCRegister& driver) {
  using namespace lavender_shift::oracle_trace;
  if (!g_active) return;
  std::lock_guard lock(g_mutex);
  ++g_recovery_calls;
  ++g_recovery[driver.u32].checks;
}

void LavenderTraceFall(PPCRegister& driver) {
  using namespace lavender_shift::oracle_trace;
  if (!g_active) return;
  std::lock_guard lock(g_mutex);
  ++g_recovery[driver.u32].falls;
}

void LavenderTraceWaypointReset(PPCRegister& driver) {
  using namespace lavender_shift::oracle_trace;
  if (!g_active) return;
  std::lock_guard lock(g_mutex);
  ++g_recovery[driver.u32].waypoint;
}

void LavenderTraceDistanceReset(PPCRegister& driver) {
  using namespace lavender_shift::oracle_trace;
  if (!g_active) return;
  std::lock_guard lock(g_mutex);
  ++g_recovery[driver.u32].distance;
}

void LavenderTraceSlowReset(PPCRegister& driver) {
  using namespace lavender_shift::oracle_trace;
  if (!g_active) return;
  std::lock_guard lock(g_mutex);
  ++g_recovery[driver.u32].slow;
}

void LavenderTraceInvertedReset(PPCRegister& driver) {
  using namespace lavender_shift::oracle_trace;
  if (!g_active) return;
  std::lock_guard lock(g_mutex);
  ++g_recovery[driver.u32].inverted;
}

void LavenderTraceRequest(PPCRegister& ai) {
  using namespace lavender_shift::oracle_trace;
  if (!g_active) return;
  std::lock_guard lock(g_mutex);
  ++g_recovery[ai.u32].requests;
}

void LavenderTracePlacement(PPCRegister& car) {
  using namespace lavender_shift::oracle_trace;
  if (!g_active) return;
  std::lock_guard lock(g_mutex);
  ++g_recovery[car.u32].placements;
}
