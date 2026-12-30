#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <limits>
#include <sstream>
#include <string>
#include <vector>

#include <rex/cvar.h>

#include "cheats.h"
#include "cheats_destination.h"
#include "cheats_locations.h"
#include "diagnostics.h"
#include "save/profile_body.h"

namespace lavender_shift::diagnostics {
void RecordEvent(std::string_view, std::initializer_list<Field>) {}
void RecordEvent(std::string_view, std::span<const Field>) {}
}  // namespace lavender_shift::diagnostics

namespace {

void Set(std::string_view name, std::string_view value) {
  assert(rex::cvar::SetFlagByName(name, value));
}

std::string ReadSourceFile(const char* relative_path) {
  std::ifstream in(relative_path);
  if (!in.is_open()) {
    std::string up = std::string("../../../") + relative_path;
    in.open(up);
  }
  assert(in.is_open());
  std::ostringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

void Be32(std::vector<uint8_t>& out, uint32_t value) {
  out.push_back(uint8_t(value >> 24));
  out.push_back(uint8_t(value >> 16));
  out.push_back(uint8_t(value >> 8));
  out.push_back(uint8_t(value));
}

void AddField(std::vector<uint8_t>& out, const std::string& name, uint8_t type) {
  Be32(out, uint32_t(name.size()));
  out.insert(out.end(), name.begin(), name.end());
  Be32(out, 0x20);
  Be32(out, 0);
  out.push_back(type);
}

std::vector<uint8_t> MakeProfileBody(uint32_t credits) {
  std::vector<uint8_t> body;
  Be32(body, 1);
  AddField(body, "Main", 0x0F);
  Be32(body, 2);
  AddField(body, "Credits", 0x03);
  Be32(body, credits);
  AddField(body, "FastTravelAnywhere", 0x00);
  body.push_back(0);
  return body;
}

}  // namespace

int main() {
  using namespace lavender_shift::cheats;

  // 1. Default-on & hot-reload contract (NO profile isolation, NO restart).
  const auto* cheats_flag = rex::cvar::GetFlagInfo("lavender_cheats");
  assert(cheats_flag != nullptr);
  assert(cheats_flag->lifecycle == rex::cvar::Lifecycle::kHotReload);
  assert(Requested());
  assert(Enabled());
  // Existing FH2 default-on event & AI cheats stay on by default.
  assert(AnyCarInEvents());
  assert(NoCatchUp());

  // 2. Verify all hot-reload toggles are hot-reloadable and default off.
  for (const char* name : {"cheat_no_damage", "cheat_always_clean", "cheat_endless_skill_chain",
                           "cheat_freeze_ai_cars", "cheat_freeze_player_car",
                           "cheat_fast_travel_anywhere", "cheat_free_camera"}) {
    const auto* info = rex::cvar::GetFlagInfo(name);
    assert(info != nullptr);
    assert(info->lifecycle == rex::cvar::Lifecycle::kHotReload);
  }
  assert(!NoDamage() && !AlwaysClean() && !EndlessSkillChain() && !FreezeAiCars() &&
         !FreezePlayerCar() && !FastTravelAnywhere() && !FreeCamera());

  // 3. Toggle cheats on and verify Active() + clamping.
  Set("cheat_time_scale", "1.5");
  Set("cheat_no_damage", "true");
  Set("cheat_always_clean", "true");
  Set("cheat_endless_skill_chain", "true");
  Set("cheat_freeze_ai_cars", "true");
  Set("cheat_freeze_player_car", "true");
  assert(std::fabs(TimeScale() - 1.5) < 1e-6);
  assert(NoDamage() && AlwaysClean() && EndlessSkillChain() && FreezeAiCars() &&
         FreezePlayerCar());
  const std::string active = Active();
  assert(active.find("time_scale=1.50") != std::string::npos);
  assert(active.find("any_car_events") != std::string::npos);
  assert(active.find("no_catch_up") != std::string::npos);
  assert(active.find("no_damage") != std::string::npos);
  assert(active.find("always_clean") != std::string::npos);
  assert(active.find("endless_skill_chain") != std::string::npos);
  assert(active.find("freeze_ai_cars") != std::string::npos);
  assert(active.find("freeze_player_car") != std::string::npos);

  // 4. Value clamps & safety on live action queues (FH2 has 5 wristbands).
  assert(RequestAddFame(50'000'000u));
  assert(FamePending());
  assert(TakePendingFame() == 10'000'000u);
  assert(!FamePending());
  assert(!RequestAddFame(0u));

  assert(RequestSetWristbandLevel(99u));
  assert(WristbandPending());
  const auto wb_high = TakePendingWristbandLevel();
  assert(wb_high && *wb_high == 5u);  // FH2 max wristband = 5 (Gold).
  assert(RequestSetWristbandLevel(0u));
  const auto wb_low = TakePendingWristbandLevel();
  assert(wb_low && *wb_low == 1u);

  assert(RequestSkillChainBoost(5'000'000, 99.0f));
  assert(SkillChainBoostPending());
  const auto sk = TakePendingSkillChainBoost();
  assert(sk && sk->add_points == 1'000'000 && std::fabs(sk->min_multiplier - 10.0f) < 1e-5f);
  assert(!RequestSkillChainBoost(100, std::numeric_limits<float>::quiet_NaN()));

  assert(RequestVehicleAction(VehicleAction::kSpeedBoost, 999.0f));
  assert(VehicleActionPending());
  const auto va_hi = TakePendingVehicleAction();
  assert(va_hi && va_hi->action == VehicleAction::kSpeedBoost &&
         std::fabs(va_hi->param - 80.0f) < 1e-5f);
  assert(!RequestVehicleAction(VehicleAction::kSpeedBoost, std::numeric_limits<float>::infinity()));

  // 5. Time of day stepping wraps cleanly [0, 24).
  Set("cheat_time_of_day", "-1.0");
  assert(std::fabs(StepTimeOfDay(1.0) - 13.0) < 1e-5);
  assert(std::fabs(StepTimeOfDay(12.0) - 1.0) < 1e-5);
  assert(std::fabs(StepTimeOfDay(-2.0) - 23.0) < 1e-5);

  // 6. Profile body edit at load.
  {
    auto body = MakeProfileBody(25000u);
    Set("cheat_set_credits", "750000");
    EditLoadedProfile(body.data(), body.size());
    assert(lavender_shift::save::ReadProfileU32(body.data(), body.size(), "Main/Credits") ==
           750000u);
    Set("cheat_set_credits", "-1");
  }

  // 7. ResetAllCheats returns every toggle/queue to stock while leaving cheats enabled.
  assert(RequestAddFame(5000u));
  assert(RequestSetWristbandLevel(4u));
  ResetAllCheats();
  assert(Enabled());
  assert(std::fabs(TimeScale() - 1.0) < 1e-6);
  assert(TimeOfDaySeconds() < 0.0);
  assert(DayLengthMinutes() == 0.0);
  assert(!FreeCamera() && !AnyCarInEvents() && !NoCatchUp() && !FastTravelAnywhere());
  assert(!NoDamage() && !AlwaysClean() && !EndlessSkillChain() && !FreezeAiCars() &&
         !FreezePlayerCar());
  assert(!FamePending() && !WristbandPending() && !SkillChainBoostPending() &&
         !VehicleActionPending());

  // 8. NEGATIVE CONTROL: Turning lavender_cheats=false disables everything live.
  Set("cheat_time_scale", "2.0");
  Set("cheat_no_damage", "true");
  Set("cheat_freeze_ai_cars", "true");
  Set("lavender_cheat_any_car_events", "true");
  Set("lavender_cheat_no_catch_up", "true");
  Set("lavender_cheats", "false");
  assert(!Enabled());
  assert(std::fabs(TimeScale() - 1.0) < 1e-6);
  assert(!AnyCarInEvents() && !NoCatchUp() && !NoDamage() && !FreezeAiCars());
  assert(!RequestAddFame(5000u));
  assert(!RequestSetWristbandLevel(5u));
  assert(!RequestSkillChainBoost(10000, 3.0f));
  assert(!RequestVehicleAction(VehicleAction::kRepairAndWash));
  assert(StepTimeOfDay(1.0) < 0.0);
  // Re-enable cleanly.
  Set("lavender_cheats", "true");
  assert(Enabled());
  ResetAllCheats();

  // 9. Destination coordinate parser & validation tests.
  const auto point = ParseDestination("-1234.5, 67.25,9000");
  assert(point && (*point == Destination{-1234.5f, 67.25f, 9000.0f}));
  assert(ParseDestination("0,0,0"));
  assert(ParseDestination("1e2,-.5,3.")->at(0) == 100.0f);
  assert(ParseDestination("-0, 5E1 ,2.5e-1"));
  for (const auto bad : {"", "1,2", "1,2,3,4", "1,,3", "1,2,3m", "1,2,3,",
                         "nan,2,3", "1,inf,3", "1,2,1e100", "100001,2,3",
                         "+1,2,3", "0x10,2,3", "1,2,3e", "1,2,--3", "1,2,1e-999",
                         "1\t,2,3", "1,2,.", "1,2,1,5"}) {
    assert(!ParseDestination(bad));
  }
  assert(!ValidDestination({0, std::numeric_limits<float>::infinity(), 0}));
  assert(!ValidDestination({0, 0, std::numeric_limits<float>::quiet_NaN()}));

  // 10. Retail FH2 Southern Europe landmark & Barn Find coordinate tables sanity checks.
  assert(kSouthernEuropeLandmarks.size() == 9u);
  for (const auto& lm : kSouthernEuropeLandmarks) {
    assert(!lm.label.empty());
    assert(ValidDestination(lm.point));
    assert(std::fabs(lm.point[0]) < 15000.0f && std::fabs(lm.point[2]) < 15000.0f);
    assert(lm.point[1] >= -50.0f && lm.point[1] <= 1000.0f);
  }
  assert(kBarnFindLocations.size() == 10u);
  for (const auto& barn : kBarnFindLocations) {
    assert(!barn.label.empty());
    assert(ValidDestination(barn.point));
    assert(std::fabs(barn.point[0]) < 15000.0f && std::fabs(barn.point[2]) < 15000.0f);
    assert(barn.point[1] >= -50.0f && barn.point[1] <= 1000.0f);
  }

  // 11. FH2 TU2 source regression guards (critical FH2 deltas vs FH1).
  const std::string actions_src = ReadSourceFile("src/cheats_actions.cpp");
  assert(actions_src.find("kWorldOf = 0x8248F578u") != std::string::npos);
  assert(actions_src.find("kRaceFeatSingleton = 0x834467D8u") != std::string::npos);
  assert(actions_src.find("kFeatChainPointsOffset = 0x550u") != std::string::npos);
  assert(actions_src.find("kFeatChainMultOffset = 0x554u") != std::string::npos);
  assert(actions_src.find("kCarPresentationWrapperVtable = 0x822503ACu") != std::string::npos);
  assert(actions_src.find("kCarPresentationBaseVtable = 0x822519ACu") != std::string::npos);
  assert(actions_src.find("kCarPresentationSubVtable = 0x82001140u") != std::string::npos);
  assert(actions_src.find("kXboxPhysicalGpuBase = 0xA0000000u") != std::string::npos);
  assert(actions_src.find("IsVerifiedCarPresentationVtable") != std::string::npos);
  assert(actions_src.find("ResolveVerifiedCarModel") != std::string::npos);

  const std::string map_src = ReadSourceFile("src/cheats_map.cpp");
  assert(map_src.find("kManagerBegin = 36u") != std::string::npos);
  assert(map_src.find("kManagerEnd = 40u") != std::string::npos);
  assert(map_src.find("kSatNavDestinationLocked = 768u") != std::string::npos);
  assert(map_src.find("kBarnFindMarker = 336u") != std::string::npos);
  assert(map_src.find("kBarnFindFoundMarker = 376u") != std::string::npos);
  assert(map_src.find("LavenderMapTravelInput(PPCRegister& r20, PPCRegister& r31)") !=
         std::string::npos);
  assert(map_src.find("LavenderMapTravelMarker(PPCRegister& r3, PPCRegister& r20, PPCRegister& r31)") !=
         std::string::npos);

  std::puts("cheats rework tests passed");
  return 0;
}
