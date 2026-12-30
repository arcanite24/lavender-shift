// Unified live cheats on the player's own profile (FH2 TU2).
//
// Preserves Lavender Shift's default-on event/AI cheats and adds the full
// hot-reloadable live cheats state, profile-body editor, and action queues:
// - lavender_cheat_any_car_events: any car can enter any event. FH2 reads an
//   event's EventRestrictions rows in TU v2 sub_82759878 (0x8275998C -> 0x82759998)
//   and stamps the event class in sub_82743170 (0x8274317C -> 0x82743240).
// - lavender_cheat_no_catch_up: AI racers behind the player get no help to
//   catch up (TU v2 0x82511B18 in sub_82511790, config at r1+464).

#include "cheats.h"
#include "cheats_travel.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include <fmt/format.h>

#include <rex/cvar.h>
#include <rex/ppc/context.h>

#include "diagnostics.h"
#include "guest_memory.h"
#include "save/profile_body.h"

REXCVAR_DEFINE_BOOL(lavender_cheats, true, "Cheats",
                    "Enable the unified live cheats system. Changes apply live to the active "
                    "profile without requiring a restart or separate profile")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_BOOL(lavender_cheat_any_car_events, true, "Cheats",
                    "Any car can enter any event: the event's car and class restrictions "
                    "are not applied")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_BOOL(lavender_cheat_no_catch_up, true, "Cheats",
                    "AI racers behind the player get no help to catch up; leaders still ease "
                    "off as in the stock game (applies to the AI racers spawned from then on)")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_DOUBLE(cheat_time_scale, 1.0, "Cheats",
                      "Game speed: the title's gameplay delta is multiplied by this (0.25 to 2)")
    .range(0.25, 2.0)
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_DOUBLE(cheat_time_of_day, -1.0, "Cheats",
                      "Hold the time of day at this hour (0 to 24, fractions allowed); -1 lets "
                      "the title's clock run")
    .range(-1.0, 24.0)
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_DOUBLE(cheat_day_length_minutes, 0.0, "Cheats",
                      "How many real minutes 24 game hours last (1 to 1440); 0 keeps the "
                      "title's rate, -1 follows this PC's clock. Scripted times of day "
                      "still apply, and cheat_time_of_day wins over it")
    .range(-1.0, 1440.0)
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_BOOL(cheat_free_camera, false, "Cheats",
                    "Switch the cameras to the title's free camera (moved with the pad); off "
                    "returns them to the player")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_BOOL(cheat_fast_travel_anywhere, false, "Cheats",
                    "Allow the map's fast travel to any road, using the title's loading and "
                    "streaming sequence; races and scripted travel locks still apply")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_BOOL(cheat_no_damage, false, "Cheats",
                    "Continuously clear visual body deformation, glass damage, and raw part "
                    "damage on the player's car")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_BOOL(cheat_always_clean, false, "Cheats",
                    "Continuously keep dirt and mud accumulation at zero on the player's car")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_BOOL(cheat_endless_skill_chain, false, "Cheats",
                    "Keep active free-roam skill chain pending timers topped up so chains do not "
                    "expire until banked or cancelled")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_BOOL(cheat_freeze_ai_cars, false, "Cheats",
                    "Hold linear velocity at zero for AI opponent and traffic vehicles")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_BOOL(cheat_freeze_player_car, false, "Cheats",
                    "Hold the player car's world position and linear velocity frozen in place")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_STRING(cheat_set_profile_fields, "", "Cheats",
                      "Set these profile fields when it next loads, once, as "
                      "Path/Name=value pairs separated by commas (for example "
                      "Main/XP=450000); \"\" leaves them. Main/CareerCar=0 alone "
                      "recovers the isolated profile without enabling cheats")
    .lifecycle(rex::cvar::Lifecycle::kRequiresRestart);
REXCVAR_DEFINE_INT32(cheat_set_credits, -1, "Cheats",
                     "Set the profile's credits to this, once: at once while it is loaded, "
                     "else when it next loads; -1 leaves them")
    .range(-1, 999999999)
    .lifecycle(rex::cvar::Lifecycle::kHotReload);

namespace lavender_shift::cheats {

namespace {

std::atomic<bool> g_profile_isolated{false};
std::atomic<bool> g_credits_applied{false};
std::atomic<int32_t> g_set_credits_value{-1};
std::atomic<bool> g_fields_applied{false};
std::mutex g_fields_mutex;
std::string g_fields_value;
std::mutex g_applied_mutex;
std::function<void(std::string_view)> g_applied;

// Live credits changes waiting for the running profile, and what they did.
std::mutex g_credits_mutex;
CreditsChange g_credits_change;
std::atomic<bool> g_credits_pending{false};
std::atomic<int64_t> g_credits_added{0};

// Live vehicle, fame, wristband, and skill chain action queues.
std::mutex g_action_mutex;
std::optional<VehicleActionRequest> g_vehicle_action;
std::atomic<bool> g_vehicle_action_pending{false};
std::atomic<uint32_t> g_pending_fame{0};
std::atomic<int32_t> g_pending_wristband{0};
std::optional<SkillChainBoostRequest> g_skill_boost;
std::atomic<bool> g_skill_boost_pending{false};

void CallApplied(std::string_view setting) {
  std::function<void(std::string_view)> applied;
  {
    std::lock_guard lock(g_applied_mutex);
    applied = g_applied;
  }
  if (applied) applied(setting);
}

void StoreBe32(uint8_t* bytes, uint32_t value) {
  bytes[0] = uint8_t(value >> 24);
  bytes[1] = uint8_t(value >> 16);
  bytes[2] = uint8_t(value >> 8);
  bytes[3] = uint8_t(value);
}

void LogOnce(std::atomic<bool>& logged, const char* name,
             std::initializer_list<diagnostics::Field> fields = {}) {
  if (logged.exchange(true, std::memory_order_acq_rel)) return;
  std::vector<diagnostics::Field> all = {{"name", name}};
  all.insert(all.end(), fields.begin(), fields.end());
  diagnostics::RecordEvent("cheat.applied", all);
}

bool SetProfileField(uint8_t* body, size_t size, std::string_view path, std::string_view text,
                     std::string& previous) {
  const auto field = save::FindProfileField(body, size, path);
  if (!field) return false;
  uint8_t* value = body + field->offset;
  const std::string owned(text);
  char* end = nullptr;
  switch (field->type) {
    case save::FieldType::kBool:
    case save::FieldType::kUInt8: {
      const unsigned long parsed = std::strtoul(owned.c_str(), &end, 10);
      if (end == owned.c_str() || *end || parsed > 0xFF) return false;
      previous = fmt::format("{}", value[0]);
      value[0] = uint8_t(parsed);
      return true;
    }
    case save::FieldType::kUInt32:
    case save::FieldType::kInt32: {
      const long long parsed = std::strtoll(owned.c_str(), &end, 10);
      if (end == owned.c_str() || *end || parsed < INT32_MIN || parsed > UINT32_MAX) return false;
      previous = fmt::format("{}", (uint32_t(value[0]) << 24) | (uint32_t(value[1]) << 16) |
                                       (uint32_t(value[2]) << 8) | uint32_t(value[3]));
      StoreBe32(value, uint32_t(parsed));
      return true;
    }
    case save::FieldType::kFloat: {
      const float parsed = std::strtof(owned.c_str(), &end);
      if (end == owned.c_str() || *end || !std::isfinite(parsed)) return false;
      uint32_t bits = (uint32_t(value[0]) << 24) | (uint32_t(value[1]) << 16) |
                      (uint32_t(value[2]) << 8) | uint32_t(value[3]);
      float old;
      std::memcpy(&old, &bits, sizeof(old));
      previous = fmt::format("{}", old);
      std::memcpy(&bits, &parsed, sizeof(bits));
      StoreBe32(value, bits);
      return true;
    }
    default:
      return false;
  }
}

void EditLoadedProfileFields(uint8_t* body, size_t size) {
  const std::string fields = REXCVAR_GET(cheat_set_profile_fields);
  const bool recovery =
      fields == kCarRecoveryFields && g_profile_isolated.load(std::memory_order_acquire);
  if ((!Enabled() && !recovery) || fields.empty() ||
      g_fields_applied.load(std::memory_order_acquire)) {
    return;
  }
  if (!save::FindProfileField(body, size, "Main/Credits")) {
    return;
  }
  if (g_fields_applied.exchange(true, std::memory_order_acq_rel)) {
    return;
  }
  size_t start = 0;
  while (start < fields.size()) {
    const size_t end = std::min(fields.find(',', start), fields.size());
    const std::string_view pair = std::string_view(fields).substr(start, end - start);
    start = end + 1;
    const size_t equals = pair.find('=');
    if (equals == std::string_view::npos) continue;
    const std::string_view path = pair.substr(0, equals);
    const std::string_view value = pair.substr(equals + 1);
    std::string previous;
    const bool set = SetProfileField(body, size, path, value, previous);
    diagnostics::RecordEvent("cheat.applied", {{"name", "cheat_set_profile_fields"},
                                               {"field", std::string(path)},
                                               {"previous", previous},
                                               {"value", std::string(value)},
                                               {"result", set ? "set" : "rejected"}});
  }
  {
    std::lock_guard lock(g_fields_mutex);
    g_fields_value = fields;
  }
  CallApplied("cheat_set_profile_fields");
}

}  // namespace

bool Requested() { return REXCVAR_GET(lavender_cheats); }

bool CarRecoveryRequested() {
  return REXCVAR_GET(cheat_set_profile_fields) == kCarRecoveryFields;
}

void SetProfileIsolated() { g_profile_isolated.store(true, std::memory_order_release); }

bool Enabled() { return Requested(); }

double TimeScale() {
  if (!Enabled()) return 1.0;
  const double scale = REXCVAR_GET(cheat_time_scale);
  return std::isfinite(scale) ? std::clamp(scale, 0.25, 2.0) : 1.0;
}

double TimeOfDaySeconds() {
  if (!Enabled()) return -1.0;
  const double hours = REXCVAR_GET(cheat_time_of_day);
  return std::isfinite(hours) && hours >= 0.0 ? std::min(hours, 24.0) * 3600.0 : -1.0;
}

double DayLengthMinutes() {
  if (!Enabled()) return 0.0;
  const double minutes = REXCVAR_GET(cheat_day_length_minutes);
  if (!std::isfinite(minutes)) return 0.0;
  if (minutes < 0.0) return kLocalClock;
  return minutes >= 1.0 ? std::min(minutes, 1440.0) : 0.0;
}

bool FreeCamera() { return Enabled() && REXCVAR_GET(cheat_free_camera); }
bool AnyCarInEvents() { return Enabled() && REXCVAR_GET(lavender_cheat_any_car_events); }
bool NoCatchUp() { return Enabled() && REXCVAR_GET(lavender_cheat_no_catch_up); }
bool FastTravelAnywhere() { return Enabled() && REXCVAR_GET(cheat_fast_travel_anywhere); }
bool NoDamage() { return Enabled() && REXCVAR_GET(cheat_no_damage); }
bool AlwaysClean() { return Enabled() && REXCVAR_GET(cheat_always_clean); }
bool EndlessSkillChain() { return Enabled() && REXCVAR_GET(cheat_endless_skill_chain); }
bool FreezeAiCars() { return Enabled() && REXCVAR_GET(cheat_freeze_ai_cars); }
bool FreezePlayerCar() { return Enabled() && REXCVAR_GET(cheat_freeze_player_car); }

bool RequestVehicleAction(VehicleAction action, float param) {
  if (!Enabled()) return false;
  if (action == VehicleAction::kSpeedBoost) {
    if (!std::isfinite(param)) return false;
    param = std::clamp(param, 5.0f, 80.0f);
  } else {
    param = 0.0f;
  }
  {
    std::lock_guard lock(g_action_mutex);
    g_vehicle_action = VehicleActionRequest{action, param};
    g_vehicle_action_pending.store(true, std::memory_order_release);
  }
  diagnostics::RecordEvent("cheat.changed",
                           {{"name", "cheat_vehicle_action"},
                            {"action", fmt::format("{}", static_cast<int>(action))},
                            {"param", fmt::format("{:.2f}", param)}});
  return true;
}

std::optional<VehicleActionRequest> TakePendingVehicleAction() {
  if (!g_vehicle_action_pending.load(std::memory_order_acquire)) return std::nullopt;
  std::lock_guard lock(g_action_mutex);
  const auto req = g_vehicle_action;
  g_vehicle_action.reset();
  g_vehicle_action_pending.store(false, std::memory_order_release);
  return req;
}

bool VehicleActionPending() {
  return g_vehicle_action_pending.load(std::memory_order_acquire) && Enabled();
}

bool RequestAddFame(uint32_t amount) {
  if (!Enabled() || amount == 0) return false;
  const uint32_t clamped = std::clamp<uint32_t>(amount, 1u, 10'000'000u);
  uint32_t cur = g_pending_fame.load(std::memory_order_acquire);
  while (true) {
    const uint64_t next = std::min<uint64_t>(uint64_t(cur) + clamped, 10'000'000ull);
    if (g_pending_fame.compare_exchange_weak(cur, static_cast<uint32_t>(next),
                                             std::memory_order_acq_rel)) {
      break;
    }
  }
  diagnostics::RecordEvent("cheat.changed",
                           {{"name", "cheat_add_fame"}, {"value", fmt::format("{}", clamped)}});
  return true;
}

uint32_t TakePendingFame() { return g_pending_fame.exchange(0u, std::memory_order_acq_rel); }

void ReturnPendingFame(uint32_t amount) {
  if (amount == 0) return;
  uint32_t cur = g_pending_fame.load(std::memory_order_acquire);
  while (true) {
    const uint64_t next = std::min<uint64_t>(uint64_t(cur) + amount, 10'000'000ull);
    if (g_pending_fame.compare_exchange_weak(cur, static_cast<uint32_t>(next),
                                             std::memory_order_acq_rel)) {
      break;
    }
  }
}

bool FamePending() { return g_pending_fame.load(std::memory_order_acquire) != 0 && Enabled(); }

bool RequestSetWristbandLevel(uint32_t level) {
  if (!Enabled()) return false;
  // FH2 has 5 wristbands: 1 Yellow, 2 Blue, 3 Purple, 4 Bronze, 5 Gold.
  const uint32_t clamped = std::clamp<uint32_t>(level, 1u, kMaxWristbandLevel);
  g_pending_wristband.store(static_cast<int32_t>(clamped), std::memory_order_release);
  diagnostics::RecordEvent(
      "cheat.changed", {{"name", "cheat_set_wristband"}, {"value", fmt::format("{}", clamped)}});
  return true;
}

std::optional<uint32_t> TakePendingWristbandLevel() {
  const int32_t level = g_pending_wristband.exchange(0, std::memory_order_acq_rel);
  if (level < 1 || level > static_cast<int32_t>(kMaxWristbandLevel)) return std::nullopt;
  return static_cast<uint32_t>(level);
}

void ReturnPendingWristbandLevel(uint32_t level) {
  if (level < 1 || level > kMaxWristbandLevel) return;
  int32_t expected = 0;
  g_pending_wristband.compare_exchange_strong(expected, static_cast<int32_t>(level),
                                              std::memory_order_acq_rel);
}

bool WristbandPending() {
  return g_pending_wristband.load(std::memory_order_acquire) > 0 && Enabled();
}

bool RequestSkillChainBoost(int32_t add_points, float min_multiplier) {
  if (!Enabled()) return false;
  if (!std::isfinite(min_multiplier)) return false;
  const int32_t pts = std::clamp<int32_t>(add_points, 0, 1'000'000);
  const float mult = std::clamp(min_multiplier, 1.0f, 10.0f);
  if (pts == 0 && mult <= 1.0f) return false;
  {
    std::lock_guard lock(g_action_mutex);
    if (g_skill_boost) {
      g_skill_boost->add_points = std::min<int32_t>(g_skill_boost->add_points + pts, 1'000'000);
      g_skill_boost->min_multiplier = std::max(g_skill_boost->min_multiplier, mult);
    } else {
      g_skill_boost = SkillChainBoostRequest{pts, mult};
    }
    g_skill_boost_pending.store(true, std::memory_order_release);
  }
  diagnostics::RecordEvent("cheat.changed",
                           {{"name", "cheat_skill_chain_boost"},
                            {"points", fmt::format("{}", pts)},
                            {"mult", fmt::format("{:.1f}", mult)}});
  return true;
}

std::optional<SkillChainBoostRequest> TakePendingSkillChainBoost() {
  if (!g_skill_boost_pending.load(std::memory_order_acquire)) return std::nullopt;
  std::lock_guard lock(g_action_mutex);
  const auto req = g_skill_boost;
  g_skill_boost.reset();
  g_skill_boost_pending.store(false, std::memory_order_release);
  return req;
}

bool SkillChainBoostPending() {
  return g_skill_boost_pending.load(std::memory_order_acquire) && Enabled();
}

double StepTimeOfDay(double delta_hours) {
  if (!Enabled() || !std::isfinite(delta_hours)) return -1.0;
  double current = REXCVAR_GET(cheat_time_of_day);
  if (!std::isfinite(current) || current < 0.0) {
    current = 12.0;
  }
  double next = std::fmod(current + delta_hours, 24.0);
  if (next < 0.0) next += 24.0;
  rex::cvar::SetFlagByName("cheat_time_of_day", fmt::format("{:.2f}", next));
  return next;
}

void ResetAllCheats() {
  rex::cvar::SetFlagByName("cheat_time_scale", "1.0");
  rex::cvar::SetFlagByName("cheat_time_of_day", "-1.0");
  rex::cvar::SetFlagByName("cheat_day_length_minutes", "0.0");
  rex::cvar::SetFlagByName("cheat_free_camera", "false");
  rex::cvar::SetFlagByName("lavender_cheat_any_car_events", "false");
  rex::cvar::SetFlagByName("lavender_cheat_no_catch_up", "false");
  rex::cvar::SetFlagByName("cheat_fast_travel_anywhere", "false");
  rex::cvar::SetFlagByName("cheat_show_collectibles", "false");
  rex::cvar::SetFlagByName("cheat_no_damage", "false");
  rex::cvar::SetFlagByName("cheat_always_clean", "false");
  rex::cvar::SetFlagByName("cheat_endless_skill_chain", "false");
  rex::cvar::SetFlagByName("cheat_freeze_ai_cars", "false");
  rex::cvar::SetFlagByName("cheat_freeze_player_car", "false");
  {
    std::lock_guard lock(g_action_mutex);
    g_vehicle_action.reset();
    g_vehicle_action_pending.store(false, std::memory_order_release);
    g_skill_boost.reset();
    g_skill_boost_pending.store(false, std::memory_order_release);
  }
  g_pending_fame.store(0u, std::memory_order_release);
  g_pending_wristband.store(0, std::memory_order_release);
  diagnostics::RecordEvent("cheat.reset_all", {});
}

void GpsDestinationApplied() { CallApplied("cheat_gps_destination"); }
void TeleportDestinationApplied() { CallApplied("cheat_teleport_destination"); }

std::string Active() {
  std::string active;
  auto append = [&](std::string entry) {
    active += fmt::format("{}{}", active.empty() ? "" : ",", entry);
  };
  if (TimeScale() != 1.0) {
    append(fmt::format("time_scale={:.2f}", TimeScale()));
  }
  if (FreeCamera()) append("free_camera");
  if (AnyCarInEvents()) append("any_car_events");
  if (NoCatchUp()) append("no_catch_up");
  if (FastTravelAnywhere()) append("fast_travel_anywhere");
  if (NoDamage()) append("no_damage");
  if (AlwaysClean()) append("always_clean");
  if (EndlessSkillChain()) append("endless_skill_chain");
  if (FreezeAiCars()) append("freeze_ai_cars");
  if (FreezePlayerCar()) append("freeze_player_car");
  if (const double seconds = TimeOfDaySeconds(); seconds >= 0.0) {
    append(fmt::format("time_of_day={:.2f}", seconds / 3600.0));
  } else if (const double minutes = DayLengthMinutes(); minutes != 0.0) {
    append(fmt::format("day_length={}",
                       minutes < 0.0 ? std::string("local") : fmt::format("{:g}", minutes)));
  }
  if (const int32_t credits = g_set_credits_value.load(std::memory_order_acquire); credits >= 0) {
    append(fmt::format("set_credits={}", credits));
  }
  if (const int64_t added = g_credits_added.load(std::memory_order_acquire); added != 0) {
    append(fmt::format("add_credits={}", added));
  }
  if (g_fields_applied.load(std::memory_order_acquire)) {
    std::lock_guard lock(g_fields_mutex);
    append(fmt::format("set_profile_fields={}", g_fields_value));
  }
  return active;
}

void EditLoadedProfile(uint8_t* body, size_t size) {
  EditLoadedProfileFields(body, size);
  const int32_t credits = REXCVAR_GET(cheat_set_credits);
  if (!Enabled() || credits < 0 || g_credits_applied.load(std::memory_order_acquire)) {
    return;
  }
  const auto field = save::FindProfileField(body, size, "Main/Credits");
  if (!field || field->type != save::FieldType::kUInt32) {
    return;
  }
  if (g_credits_applied.exchange(true, std::memory_order_acq_rel)) {
    return;
  }
  uint8_t* value = body + field->offset;
  const uint32_t previous = (uint32_t(value[0]) << 24) | (uint32_t(value[1]) << 16) |
                            (uint32_t(value[2]) << 8) | uint32_t(value[3]);
  StoreBe32(value, static_cast<uint32_t>(credits));
  g_set_credits_value.store(credits, std::memory_order_release);
  {
    std::lock_guard lock(g_credits_mutex);
    if (g_credits_change.set == credits) {
      g_credits_change.set = -1;
      g_credits_pending.store(g_credits_change.add != 0, std::memory_order_release);
    }
  }
  diagnostics::RecordEvent("cheat.applied", {{"name", "cheat_set_credits"},
                                             {"previous", fmt::format("{}", previous)},
                                             {"value", fmt::format("{}", credits)},
                                             {"when", "load"}});
  CallApplied("cheat_set_credits");
}

void AddCredits(int32_t amount) {
  if (!Enabled() || amount == 0) return;
  {
    std::lock_guard lock(g_credits_mutex);
    g_credits_change.add += amount;
    g_credits_pending.store(true, std::memory_order_release);
  }
  diagnostics::RecordEvent("cheat.changed",
                           {{"name", "cheat_add_credits"}, {"value", fmt::format("{}", amount)}});
}

bool CreditsPending() {
  return g_credits_pending.load(std::memory_order_acquire) && Enabled();
}

CreditsChange TakeCredits() {
  std::lock_guard lock(g_credits_mutex);
  const CreditsChange change = g_credits_change;
  g_credits_change = CreditsChange{};
  g_credits_pending.store(false, std::memory_order_release);
  return change;
}

void ReturnCredits(const CreditsChange& change) {
  std::lock_guard lock(g_credits_mutex);
  if (g_credits_change.set < 0) {
    g_credits_change.set = change.set;
    g_credits_change.add += change.add;
  }
  g_credits_pending.store(g_credits_change.set >= 0 || g_credits_change.add != 0,
                          std::memory_order_release);
}

void CreditsApplied(const CreditsChange& change, uint32_t previous, uint32_t value) {
  if (change.set >= 0) {
    g_set_credits_value.store(int32_t(change.set), std::memory_order_release);
  }
  g_credits_added.fetch_add(change.add, std::memory_order_acq_rel);
  diagnostics::RecordEvent("cheat.applied",
                           {{"name", change.set >= 0 ? "cheat_set_credits" : "cheat_add_credits"},
                            {"set", fmt::format("{}", change.set)},
                            {"add", fmt::format("{}", change.add)},
                            {"previous", fmt::format("{}", previous)},
                            {"value", fmt::format("{}", value)},
                            {"when", "live"}});
  if (change.set >= 0) {
    CallApplied("cheat_set_credits");
  }
}

void SetAppliedCallback(std::function<void(std::string_view setting)> callback) {
  std::lock_guard lock(g_applied_mutex);
  g_applied = std::move(callback);
}

void InstallChangeLog() {
  for (const char* name : {"lavender_cheats", "lavender_cheat_any_car_events",
                           "lavender_cheat_no_catch_up", "cheat_time_scale", "cheat_time_of_day",
                           "cheat_day_length_minutes", "cheat_free_camera",
                           "cheat_show_collectibles", "cheat_fast_travel_anywhere",
                           "cheat_saved_destination", "cheat_no_damage", "cheat_always_clean",
                           "cheat_endless_skill_chain", "cheat_freeze_ai_cars",
                           "cheat_freeze_player_car", "disable_bloom", "disable_motion_blur",
                           "disable_depth_of_field", "force_trilinear_filtering",
                           "lavender_cpu_profiler"}) {
    rex::cvar::RegisterChangeCallback(name, [](std::string_view name, std::string_view value) {
      diagnostics::RecordEvent("cheat.changed",
                               {{"name", std::string(name)}, {"value", std::string(value)}});
    });
  }
  rex::cvar::RegisterChangeCallback(
      "cheat_set_credits", [](std::string_view name, std::string_view value) {
        const std::string owned(value);
        char* end = nullptr;
        const long credits = std::strtol(owned.c_str(), &end, 10);
        if (!Enabled() || end == owned.c_str() || *end || credits < 0) {
          return;
        }
        {
          std::lock_guard lock(g_credits_mutex);
          g_credits_change.set = credits;
          g_credits_change.add = 0;
          g_credits_pending.store(true, std::memory_order_release);
        }
        diagnostics::RecordEvent("cheat.changed",
                               {{"name", std::string(name)}, {"value", std::string(value)}});
      });
}

}  // namespace lavender_shift::cheats

// ---- Existing FH2 TU2 mid-asm hooks (preserved intact) -------------------

// TU v2 0x8275998C (FH1 v4 0x826AF10C), jumping to 0x82759998: r25 is the
// event id whose restriction row is about to be decoded.
bool LavenderAnyCarEventRestriction(PPCRegister& r25) {
  if (!lavender_shift::cheats::AnyCarInEvents()) return false;
  static std::mutex mutex;
  static std::set<uint32_t> logged;
  bool first = false;
  {
    std::lock_guard lock(mutex);
    first = logged.size() < 64 && logged.insert(r25.u32).second;
  }
  if (first) {
    lavender_shift::diagnostics::RecordEvent(
        "cheat.applied",
        {{"name", "lavender_cheat_any_car_events"}, {"event_id", std::to_string(r25.u32)}});
  }
  return true;
}

// TU v2 0x8274317C (FH1 v4 0x8269B3C4), jumping to the epilogue at
// 0x82743240: r4 is the limit derived from the event's TargetClass.
bool LavenderAnyCarEventClass(PPCRegister& r4) {
  if (!lavender_shift::cheats::AnyCarInEvents()) return false;
  static std::atomic<bool> logged{false};
  lavender_shift::cheats::LogOnce(logged, "lavender_cheat_any_car_events",
                                  {{"class_limit", std::to_string(r4.u32 & 0xFFu)}});
  return true;
}

// TU v2 0x82511B18 (FH1 v4 0x82521228): the AI racer's config at r1+464 has
// just been filled. Offsets from the AISkills and AIRubberbands readers.
void LavenderAiSpawnConfig(PPCRegister& r1) {
  if (!lavender_shift::cheats::NoCatchUp()) return;
  namespace guest = lavender_shift::guest;
  const uint32_t config = r1.u32 + 464;
  if (!guest::Readable(config, 452)) return;
  constexpr float kOutOfReach = 100000.0f;
  // Trailing help. The rubber band at +416 to +432 (an AI ahead easing off)
  // is left as the event set it.
  guest::StoreF32(config + 336, 0.0f);         // DistBehindForMaxPerformance: off
  guest::StoreF32(config + 344, 0.0f);         // DistBehindForTorqueBoost: off
  guest::StoreF32(config + 348, 1.0f);         // FarBehindTorqueBoost: none
  guest::StoreU32(config + 360, 0);            // TorqueBoostCheatLevel
  guest::StoreF32(config + 436, kOutOfReach);  // StartCatchUpDistance
  guest::StoreF32(config + 440, kOutOfReach);  // StopCatchUpDistance
  guest::StoreF32(config + 444, 0.0f);         // CatchUpFactor
  static std::atomic<uint32_t> spawned{0};
  const uint32_t count = spawned.fetch_add(1, std::memory_order_relaxed);
  if (count < 32) {
    lavender_shift::diagnostics::RecordEvent(
        "cheat.applied",
        {{"name", "lavender_cheat_no_catch_up"}, {"config", fmt::format("{:08X}", config)}});
  }
}
