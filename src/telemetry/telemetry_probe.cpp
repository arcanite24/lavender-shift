#include "telemetry/telemetry_probe.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>

#include <fmt/format.h>

#include <rex/cvar.h>
#include <rex/filesystem.h>
#include <rex/input/dualsense.h>
#include <rex/input/input_system.h>
#include <rex/logging.h>
#include <rex/logging/api.h>

#include "guest_memory.h"
#include "native_renderer/forzatech_bridge/fh2_car_l4.h"
#include "native_renderer/forzatech_bridge/forzatech_bridge.h"
#include "render_settings.h"
#include "telemetry/forza_dash.h"
#include "telemetry/telemetry_out.h"

REXCVAR_DEFINE_BOOL(telemetry_probe, false, "Telemetry",
                    "Record candidate car fields (suspension, surface, wheel slip, body motion) "
                    "to telemetry-probe-<time>.csv beside the runtime log, to confirm them "
                    "against a drive")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_BOOL(pad_ds_log_telemetry, false, "Input",
                    "Log the player car's RPM, gear, ABS and wheel slip periodically as read "
                    "for DualSense trigger effects")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);

namespace lavender_shift::telemetry {

namespace {

using Clock = std::chrono::steady_clock;
using lavender_shift::native_renderer::forzatech_bridge::Fh2CarL4Layout;

// Verified FH2 TU2 ICarDynamics / CWheel offsets (Fh2CarL4Layout +
// forzatech_bridge.cpp + TU2 recomp.28.cpp:109389-109420).
namespace fh2_dyn {
constexpr uint32_t kEngineSpeed = 324u;     // f32 rad/s
constexpr uint32_t kRedline = 452u;         // f32 rad/s
constexpr uint32_t kIdle = 1228u;           // f32 rad/s
constexpr uint32_t kGear = 2240u;           // u8: 0 reverse, 1-8, 9 neutral
constexpr uint32_t kAbsActive = 3020u;      // s32, rewritten every step
constexpr uint32_t kSpeed = 3128u;          // f32 m/s
constexpr uint32_t kAbsAssist = 3436u;      // s32 ABS assist setting
constexpr uint32_t kControls = 3904u;       // f32[5]: gas, brake, steer, clutch, handbrake
constexpr uint32_t kControlGas = 0u;
constexpr uint32_t kControlBrake = 4u;
constexpr uint32_t kControlSteer = 8u;
constexpr uint32_t kControlClutch = 12u;
constexpr uint32_t kControlHandbrake = 16u;
// Verified TU2 CWheel spring calculation (recomp.28.cpp:109389-109420):
//   spring_force = (wheel[+0] - wheel[+876]) * wheel[+844]
constexpr uint32_t kWheelSuspensionPos = 0u;
constexpr uint32_t kWheelSpringRate = 844u;
constexpr uint32_t kWheelSuspensionRest = 876u;
constexpr uint32_t kWheelForce = 676u;
constexpr uint32_t kWheelPen = 724u;
constexpr float kRadPerSecToRpm = 9.5492966f;
// ForzaTech 360 guest wheel order is [0=FL, 1=FR, 2=RR, 3=RL]; FM7 Dash and
// DualSense expect [0=FL, 1=FR, 2=RL, 3=RR].
constexpr uint32_t kGuestWheelForFm7[4] = {0u, 1u, 3u, 2u};
}  // namespace fh2_dyn

struct ProbeFile {
  ProbeFile(const char* file_suffix, std::chrono::milliseconds row_period)
      : suffix(file_suffix), period(row_period) {}
  const char* suffix;
  std::chrono::milliseconds period;
  std::ofstream out;
  bool header_written = false;
  bool failed = false;
  Clock::time_point next{};
};

std::mutex g_mutex;
ProbeFile g_fast{"", std::chrono::milliseconds(33)};
ProbeFile g_slow{"-block", std::chrono::milliseconds(500)};
Clock::time_point g_start = Clock::now();

struct TelemetryStill {
  bool valid = false;
  std::array<float, 10> values{};
  Clock::time_point since{};
};
TelemetryStill g_telemetry_still;

std::string Stamp() {
  const std::time_t now = std::time(nullptr);
  std::tm local{};
#ifdef _WIN32
  localtime_s(&local, &now);
#else
  localtime_r(&local, &now);
#endif
  return fmt::format("{:04}{:02}{:02}-{:02}{:02}{:02}", local.tm_year + 1900, local.tm_mon + 1,
                     local.tm_mday, local.tm_hour, local.tm_min, local.tm_sec);
}

bool Due(ProbeFile& file) {
  if (!REXCVAR_GET(telemetry_probe) || file.failed) return false;
  std::lock_guard lock(g_mutex);
  const auto now = Clock::now();
  if (now < file.next) return false;
  file.next = now + file.period;
  return true;
}

void Write(ProbeFile& file, std::string_view header, const std::vector<float>& values) {
  std::lock_guard lock(g_mutex);
  if (file.failed) return;
  if (!file.out.is_open()) {
    static const std::string stamp = Stamp();
    const std::filesystem::path log = rex::to_path(REXCVAR_GET(log_file));
    const std::filesystem::path dir = log.has_parent_path() ? log.parent_path() : ".";
    const auto path = dir / fmt::format("telemetry-probe-{}{}.csv", stamp, file.suffix);
    file.out.open(path, std::ios::out | std::ios::trunc);
    if (!file.out) {
      file.failed = true;
      REXLOG_WARN("Telemetry probe: cannot write {}", rex::path_to_utf8(path));
      return;
    }
    REXLOG_INFO("Telemetry probe: recording to {}", rex::path_to_utf8(path));
  }
  if (!file.header_written) {
    file.out << "t_ms," << header << '\n';
    file.header_written = true;
  }
  const auto ms =
      std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - g_start).count();
  std::string row = std::to_string(ms);
  for (const float value : values) {
    row += ',';
    if (std::isfinite(value)) row += fmt::format("{:.6g}", value);
  }
  row += '\n';
  file.out << row;
}

uint32_t ReadGuestPtr(uint32_t field, uint32_t size) {
  if (!guest::Readable(field, 4u)) return 0u;
  const uint32_t value = guest::LoadU32(field);
  return (value && guest::Readable(value, size)) ? value : 0u;
}

uint32_t FindPlayerCar(uint32_t& out_dyn) {
  out_dyn = 0u;
  const uint32_t world = render_settings::World();
  if (!world || !guest::Readable(world, 0x104u)) return 0u;
  const uint32_t begin = guest::LoadU32(world + 128u);
  const uint32_t end = guest::LoadU32(world + 132u);
  if (end <= begin || end - begin > 4u * 64u || !guest::Readable(begin, end - begin)) {
    return 0u;
  }
  constexpr uint32_t kDynSize =
      Fh2CarL4Layout::kWheelArrayOfs + 4u * Fh2CarL4Layout::kWheelStride;
  for (uint32_t entry = begin; entry < end; entry += 4u) {
    const uint32_t car = ReadGuestPtr(entry, Fh2CarL4Layout::kCarDriverTypeOfs + 4u);
    if (!car) continue;
    if (guest::LoadU32(car + Fh2CarL4Layout::kCarDriverTypeOfs) != 0u) continue;
    const uint32_t dyn = ReadGuestPtr(car + Fh2CarL4Layout::kCarDynamicsOfs, kDynSize);
    if (dyn) {
      out_dyn = dyn;
      return car;
    }
  }
  return 0u;
}

}  // namespace

bool ProbeWanted() { return REXCVAR_GET(telemetry_probe); }
bool ProbeFastDue() { return Due(g_fast); }
bool ProbeSlowDue() { return Due(g_slow); }

void ProbeWriteFast(std::string_view header, const std::vector<float>& values) {
  Write(g_fast, header, values);
}

void ProbeWriteSlow(std::string_view header, const std::vector<float>& values) {
  Write(g_slow, header, values);
}

void Update() {
  namespace ds = rex::input::dualsense;
  auto* input = rex::input::InputSystem::Live();
  const bool dualsense_wanted =
      input && (ds::CurrentTriggerSettings().mode != ds::TriggerMode::kOff ||
                ds::CurrentLightbarMode() == ds::LightbarMode::kRpm);
  const bool udp_wanted = Wanted();
  const bool probe_wanted = ProbeWanted();
  if (!dualsense_wanted && !udp_wanted && !probe_wanted) {
    return;
  }

  uint32_t dyn = 0u;
  const uint32_t car = FindPlayerCar(dyn);
  const bool player = (car != 0u && dyn != 0u);
  const bool narrow = native_renderer::forzatech_bridge::IsNarrowView();
  if (input) {
    input->SetFeedbackDriving(player && !narrow);
  }

  static uint32_t log_frames = 0;
  const bool log = REXCVAR_GET(pad_ds_log_telemetry) && ++log_frames >= 30;
  if (log) log_frames = 0;

  if (!player) {
    g_telemetry_still = {};
    if (udp_wanted) {
      Send({});
    }
    if (log) {
      REXLOG_INFO("Car telemetry: no player car (world {:08X})", render_settings::World());
    }
    return;
  }

  ds::CarTelemetry t;
  t.valid = true;
  t.rpm = guest::LoadF32(dyn + fh2_dyn::kEngineSpeed) * fh2_dyn::kRadPerSecToRpm;
  t.redline_rpm = guest::LoadF32(dyn + fh2_dyn::kRedline) * fh2_dyn::kRadPerSecToRpm;
  const uint8_t raw_gear = guest::LoadU8(dyn + fh2_dyn::kGear);
  t.gear = raw_gear == 0u ? -1 : raw_gear >= 9u ? 0 : int(raw_gear);
  t.speed_mps = guest::LoadF32(dyn + fh2_dyn::kSpeed);
  t.abs_active = guest::LoadU32(dyn + fh2_dyn::kAbsActive) != 0u;

  float slip[4] = {};
  for (uint32_t w = 0; w < 4u; ++w) {
    const uint32_t gw = fh2_dyn::kGuestWheelForFm7[w];
    const uint32_t wheel =
        dyn + Fh2CarL4Layout::kWheelArrayOfs + gw * Fh2CarL4Layout::kWheelStride;
    const float value = guest::LoadF32(wheel + Fh2CarL4Layout::kWheelSlipRatioOfs);
    const bool contact = guest::LoadU8(wheel + Fh2CarL4Layout::kWheelContactOfs) != 0u;
    slip[w] = (std::isfinite(value) && contact) ? value : 0.0f;
  }
  auto axle = [](float a, float b) { return std::fabs(a) >= std::fabs(b) ? a : b; };
  const float direction = t.gear < 0 ? -1.0f : 1.0f;
  t.front_slip = direction * axle(slip[0], slip[1]);
  t.rear_slip = direction * axle(slip[2], slip[3]);
  t.driven_front = t.front_slip > t.rear_slip;
  t.driven_rear = !t.driven_front;

  if (!std::isfinite(t.rpm) || !std::isfinite(t.redline_rpm)) return;
  if (input) {
    input->SetCarTelemetry(t);
  }

  CarSample sample;
  sample.driving = !narrow;
  sample.rpm = t.rpm;
  const float idle_rads = guest::LoadF32(dyn + fh2_dyn::kIdle);
  sample.idle_rpm = std::isfinite(idle_rads) ? idle_rads * fh2_dyn::kRadPerSecToRpm : 0.0f;
  sample.redline_rpm = t.redline_rpm;
  sample.gear = t.gear;
  sample.speed_mps = std::isfinite(t.speed_mps) ? std::fabs(t.speed_mps) : 0.0f;

  static uint32_t travel_car = 0u;
  static std::array<float, 4> travel_min{}, travel_max{};
  if (travel_car != dyn) {
    travel_car = dyn;
    travel_min.fill(-0.02f);
    travel_max.fill(0.02f);
  }

  for (uint32_t w = 0; w < 4u; ++w) {
    const uint32_t gw = fh2_dyn::kGuestWheelForFm7[w];
    const uint32_t wheel =
        dyn + Fh2CarL4Layout::kWheelArrayOfs + gw * Fh2CarL4Layout::kWheelStride;
    const bool contact = guest::LoadU8(wheel + Fh2CarL4Layout::kWheelContactOfs) != 0u;
    sample.wheel_slip[w] = direction * slip[w];
    const float angle = guest::LoadF32(wheel + Fh2CarL4Layout::kWheelSlipAngleOfs);
    sample.wheel_slip_angle[w] = (std::isfinite(angle) && contact) ? angle : 0.0f;
    const float omega = guest::LoadF32(wheel + Fh2CarL4Layout::kWheelOmegaOfs);
    sample.wheel_speed_rad_s[w] = std::isfinite(omega) ? omega : 0.0f;
    const float travel = guest::LoadF32(wheel + fh2_dyn::kWheelSuspensionPos) -
                         guest::LoadF32(wheel + fh2_dyn::kWheelSuspensionRest);
    if (std::isfinite(travel) && std::fabs(travel) < 2.0f) {
      sample.suspension_m[w] = travel;
      travel_min[w] = std::min(travel_min[w], travel);
      travel_max[w] = std::max(travel_max[w], travel);
      sample.suspension_normalized[w] =
          (travel - travel_min[w]) / std::max(1e-4f, travel_max[w] - travel_min[w]);
    }
  }

  const uint32_t controls = dyn + fh2_dyn::kControls;
  sample.throttle = guest::LoadF32(controls + fh2_dyn::kControlGas);
  sample.brake = guest::LoadF32(controls + fh2_dyn::kControlBrake);
  sample.steer = guest::LoadF32(controls + fh2_dyn::kControlSteer);
  sample.clutch = guest::LoadF32(controls + fh2_dyn::kControlClutch);
  sample.handbrake = guest::LoadF32(controls + fh2_dyn::kControlHandbrake);
  sample.velocity_forward_mps = direction * sample.speed_mps;

  // Detect paused simulation (identical physics values for >= 500 ms).
  const std::array<float, 10> values = {
      sample.rpm,          sample.speed_mps,     sample.wheel_speed_rad_s[0],
      sample.wheel_speed_rad_s[1], sample.wheel_speed_rad_s[2], sample.wheel_speed_rad_s[3],
      sample.suspension_m[0],      sample.suspension_m[1],      sample.suspension_m[2],
      sample.suspension_m[3]};
  const auto now = Clock::now();
  if (!g_telemetry_still.valid || values != g_telemetry_still.values) {
    g_telemetry_still.valid = true;
    g_telemetry_still.values = values;
    g_telemetry_still.since = now;
  }
  if (now - g_telemetry_still.since >= std::chrono::milliseconds(500)) {
    sample.driving = false;
  }
  if (MovingOnly() && std::fabs(sample.speed_mps) < 0.5f) {
    sample.driving = false;
  }

  if (udp_wanted) {
    Send(sample);
  }

  if (ProbeFastDue()) {
    static const std::string header = [] {
      std::string h = "speed,rpm,gear,throttle,brake,steer";
      for (int w = 0; w < 4; ++w) {
        for (const char* f : {"pos0", "rest876", "rate844", "force676", "pen724", "surf337",
                              "contact800", "radius832", "wspeed12", "slip496", "angle520"}) {
          h += fmt::format(",w{}_{}", w, f);
        }
      }
      return h;
    }();
    std::vector<float> row = {sample.speed_mps, sample.rpm, float(sample.gear), sample.throttle,
                              sample.brake, sample.steer};
    for (uint32_t w = 0; w < 4u; ++w) {
      const uint32_t gw = fh2_dyn::kGuestWheelForFm7[w];
      const uint32_t wheel =
          dyn + Fh2CarL4Layout::kWheelArrayOfs + gw * Fh2CarL4Layout::kWheelStride;
      row.push_back(guest::LoadF32(wheel + fh2_dyn::kWheelSuspensionPos));
      row.push_back(guest::LoadF32(wheel + fh2_dyn::kWheelSuspensionRest));
      row.push_back(guest::LoadF32(wheel + fh2_dyn::kWheelSpringRate));
      row.push_back(guest::LoadF32(wheel + fh2_dyn::kWheelForce));
      row.push_back(guest::LoadF32(wheel + fh2_dyn::kWheelPen));
      row.push_back(float(guest::LoadU8(wheel + Fh2CarL4Layout::kWheelSurfaceOfs)));
      row.push_back(float(guest::LoadU8(wheel + Fh2CarL4Layout::kWheelContactOfs)));
      row.push_back(guest::LoadF32(wheel + Fh2CarL4Layout::kWheelRadiusOfs));
      row.push_back(guest::LoadF32(wheel + Fh2CarL4Layout::kWheelOmegaOfs));
      row.push_back(guest::LoadF32(wheel + Fh2CarL4Layout::kWheelSlipRatioOfs));
      row.push_back(guest::LoadF32(wheel + Fh2CarL4Layout::kWheelSlipAngleOfs));
    }
    ProbeWriteFast(header, row);
  }
  if (ProbeSlowDue()) {
    static const std::string header = [] {
      std::string h;
      for (uint32_t o = 0; o < Fh2CarL4Layout::kWheelArrayOfs; o += 4u) {
        h += fmt::format("{}d{}", o ? "," : "", o);
      }
      return h;
    }();
    std::vector<float> row;
    row.reserve(Fh2CarL4Layout::kWheelArrayOfs / 4u);
    for (uint32_t o = 0; o < Fh2CarL4Layout::kWheelArrayOfs; o += 4u) {
      row.push_back(guest::LoadF32(dyn + o));
    }
    ProbeWriteSlow(header, row);
  }

  if (log) {
    REXLOG_INFO(
        "Car telemetry: rpm {:.0f} redline {:.0f} gear {} speed {:.1f} abs {} slip "
        "{:+.2f} {:+.2f} {:+.2f} {:+.2f} abs_assist {} narrow {}",
        t.rpm, t.redline_rpm, t.gear, t.speed_mps, t.abs_active ? 1 : 0, slip[0], slip[1],
        slip[2], slip[3], guest::LoadU32(dyn + fh2_dyn::kAbsAssist), narrow ? 1 : 0);
  }
}

}  // namespace lavender_shift::telemetry
