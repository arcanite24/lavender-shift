#include "cheats_actions.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <initializer_list>
#include <optional>
#include <string>

#include <fmt/format.h>

#include <rex/memory.h>
#include <rex/system/function_dispatcher.h>
#include <rex/system/kernel_state.h>
#include <rex/system/thread_state.h>
#include <rex/system/xmemory.h>

#include "cheats.h"
#include "diagnostics.h"
#include "dlc_treasure_map.h"

namespace lavender_shift::cheats {

namespace {

// Verified FH2 TU2 guest addresses and struct offsets (default_tu2_ghidra.pe / TU2 PPC).
// World resolution: slot = sub_8248F578([0x83422224], 0); world = [slot]
// (NEVER FH1 [[[holder]+4]+4]).
constexpr uint32_t kGameHolder = 0x83422224u;
constexpr uint32_t kWorldOf = 0x8248F578u;
constexpr uint32_t kHolderUserOffset = 108u;

// Profile credits accessors (verified in src/trainer.cpp).
constexpr uint32_t kProfileFromUser = 0x8254F878u;
constexpr uint32_t kProfileCredits = 0x82546378u;
constexpr uint32_t kProfileSetCredits = 0x825521E8u;
constexpr uint32_t kProfileLoadedOffset = 40u;
constexpr int64_t kMaximumCredits = 999'999'999;

// Profile Value Tree API (verified in sub_82729B88 & sub_82857CD4).
constexpr uint32_t kProfileHolder = 0x8344DA70u;
constexpr uint32_t kGetProfile = 0x829D1F70u;
constexpr uint32_t kProfileTreeVtableOffset = 88u;
constexpr uint32_t kMakeUInt32Value = 0x82D8E900u;
constexpr uint32_t kSetValueTreePath = 0x82551830u;
constexpr uint32_t kDestroyValue = 0x82D8E010u;
constexpr uint32_t kWristbandPathLiteral = 0x8201C20Cu;  // "Main/WristbandLevel"

// Free Camera API (verified in sub_82A75890; mode 6 = Free Camera).
constexpr uint32_t kCameraCount = 0x82496CF0u;
constexpr uint32_t kCameraController = 0x82496D20u;
constexpr uint32_t kCameraPlayerController = 0x82496B28u;
constexpr uint32_t kCameraSetMode = 0x829C5018u;
constexpr uint32_t kCameraResetToPlayer = 0x8262C1E8u;
constexpr uint32_t kFreeCameraMode = 6u;

// Time of day (verified in src/trainer.cpp & src/render_settings.cpp).
constexpr uint32_t kWorldTimeOfDayOffset = 232u;
constexpr uint32_t kTimeOfDaySecondsOffset = 10488u;
constexpr uint32_t kTimeOfDayScriptHoldOffset = 10505u;
constexpr double kSecondsPerDay = 86400.0;

// CFameManager lookup and award path (verified in TU2 PPC: world+224 via
// sub_82497A38(world, 0), vt 0x820A20EC, slot 8 (+32) = sub_82A5DB18).
constexpr uint32_t kGetPlayerFameManager = 0x82497A38u;
constexpr uint32_t kFameAddVtableOffset = 32u;
constexpr uint32_t kReleaseResourcePtr = 0x82F484E0u;

// CRaceFeatComponent (CRITICAL FH2 TU2 DELTAS vs FH1):
// - 0x834467D8 is a DIRECT GLOBAL POINTER CRaceFeatComponent* (NOT a component index).
// - Chain points at +0x550 (1360, int32_t) and multiplier at +0x554 (1364, float),
//   both shifted -4 bytes vs FH1 (+0x554 / +0x558).
constexpr uint32_t kRaceFeatSingleton = 0x834467D8u;
constexpr uint32_t kFeatPendingBegin = 0x30u;
constexpr uint32_t kFeatPendingEnd = 0x34u;
constexpr uint32_t kFeatPendingStride = 16u;
constexpr uint32_t kFeatPendingTimerOffset = 8u;
constexpr uint32_t kFeatChainPointsOffset = 0x550u;
constexpr uint32_t kFeatChainMultOffset = 0x554u;

// World cars vector and vehicle physics/presentation offsets (verified TU2).
constexpr uint32_t kWorldSessionOffset = 124u;
constexpr uint32_t kSessionGameModeOffset = 56u;
constexpr uint32_t kWorldCarsBegin = 128u;
constexpr uint32_t kWorldCarsEnd = 132u;
constexpr uint32_t kCarDynamicsOffset = 0x2D90u;
constexpr uint32_t kCarPresentationInterfaceOffset = 0x2D94u;
constexpr uint32_t kCarPresentationWrapperVtable = 0x822503ACu;
constexpr uint32_t kCarPresentationBaseVtable = 0x822519ACu;
constexpr uint32_t kCarPresentationSubVtable = 0x82001140u;
constexpr uint32_t kCarDriverTypeOffset = 11728u;
constexpr uint32_t kCarIdOffset = 11856u;
constexpr uint32_t kCarDirtFallbackOffset = 15432u;  // +160 vs FH1 (15272)
constexpr uint32_t kCarDirtSecondaryOffset = 15436u;
constexpr uint32_t kDynamicsToBodyDelta = 0xAD0u;
constexpr uint32_t kBodyBasisRxOffset = 0x70u;
constexpr uint32_t kBodyBasisRyOffset = 0x80u;
constexpr uint32_t kBodyBasisRzOffset = 0x90u;
constexpr uint32_t kBodyLinearVelOffset = 0xC0u;
constexpr uint32_t kBodyCgPosOffset = 0x4EE0u;
constexpr uint32_t kBodyCheckSize = 0x4EF0u;

constexpr uint32_t kPresVoxelGridOffset = 5228u;
constexpr uint32_t kPresVoxelGridBytes = 32000u;
constexpr uint32_t kPresCarModelOffset = 5676u;
constexpr uint32_t kCarModelDirtOffset = 988u;
constexpr uint32_t kCarModelHasDamageOffset = 992u;
constexpr uint32_t kCarModelAabbMinOffset = 32672u;
constexpr uint32_t kCarModelAabbMaxOffset = 32688u;
constexpr uint32_t kCarModelPartsBeginOffset = 32844u;
constexpr uint32_t kCarModelPartsEndOffset = 32848u;
constexpr uint32_t kCarModelCarIdOffset = 32884u;
constexpr uint32_t kCarPartGlassBrokenOffset = 30u;
constexpr uint32_t kCarPartRawDamageOffset = 256u;
constexpr uint32_t kXboxPhysicalGpuBase = 0xA0000000u;

// Simulation-thread-only retry & state variables.
uint32_t g_fame_retry_steps = 0;
uint32_t g_wristband_retry_steps = 0;
uint32_t g_credits_retry_steps = 0;
bool g_free_camera_applied = false;
uint32_t g_frozen_car = 0;
std::array<float, 3> g_frozen_pos{};
bool g_frozen_active = false;

bool Readable(uint32_t address, uint32_t size) {
  if (address == 0 || size == 0 || address + size - 1u < address) return false;
  auto* ks = rex::system::kernel_state();
  auto* memory = ks ? ks->memory() : nullptr;
  if (!memory) return false;
  const uint32_t end = address + size - 1u;
  auto* heap = memory->LookupHeap(address);
  if (!heap || heap->QueryRangeAccess(address, end) == rex::memory::PageAccess::kNoAccess) {
    return false;
  }
  const size_t page_size = rex::memory::page_size();
  uint64_t cursor = address;
  while (cursor <= end) {
    auto* host = memory->TranslateVirtual(static_cast<uint32_t>(cursor));
    if (!rex::memory::IsHostReadable(host)) {
      return false;
    }
    const size_t page_left = page_size - (reinterpret_cast<uintptr_t>(host) % page_size);
    cursor += std::min<uint64_t>(uint64_t(end) - cursor + 1u, page_left);
  }
  return true;
}

uint32_t Load32(uint32_t address) {
  auto* base = rex::system::kernel_state()->memory()->virtual_membase();
  return static_cast<uint32_t>(*rex::memory::GuestPtr<rex::be_u32*>(base, address));
}

uint8_t Load8(uint32_t address) {
  auto* base = rex::system::kernel_state()->memory()->virtual_membase();
  return *rex::memory::GuestPtr<uint8_t*>(base, address);
}

int32_t LoadS32(uint32_t address) { return static_cast<int32_t>(Load32(address)); }

float LoadF32(uint32_t address) { return std::bit_cast<float>(Load32(address)); }

void Store32(uint32_t address, uint32_t value) {
  auto* base = rex::system::kernel_state()->memory()->virtual_membase();
  *rex::memory::GuestPtr<rex::be_u32*>(base, address) = value;
}

void Store8(uint32_t address, uint8_t value) {
  auto* base = rex::system::kernel_state()->memory()->virtual_membase();
  *rex::memory::GuestPtr<uint8_t*>(base, address) = value;
}

void StoreF32(uint32_t address, float value) { Store32(address, std::bit_cast<uint32_t>(value)); }

uint32_t LoadPointer(uint32_t address, uint32_t size) {
  if (!Readable(address, 4u)) return 0u;
  const uint32_t value = Load32(address);
  return Readable(value, size) ? value : 0u;
}

uint32_t CallGuest(uint32_t address, std::initializer_list<uint32_t> arg_list) {
  auto* ks = rex::system::kernel_state();
  if (!ks) return 0u;
  auto* dispatcher = ks->function_dispatcher();
  if (!dispatcher || !dispatcher->GetFunction(address)) return 0u;
  uint64_t args[8]{};
  size_t count = 0;
  for (uint32_t a : arg_list) {
    if (count < 8u) args[count++] = a;
  }
  return uint32_t(dispatcher->ExecuteTrap(rex::runtime::ThreadState::Get(), address, args, count));
}

// Verified FH2 TU2 world resolution: slot = sub_8248F578([0x83422224], 0); world = [slot].
uint32_t ResolveWorld(uint32_t min_size = 136u) {
  const uint32_t game = LoadPointer(kGameHolder, 8u);
  if (game == 0u) return 0u;
  const uint32_t slot = CallGuest(kWorldOf, {game, 0u});
  return slot ? LoadPointer(slot, min_size) : 0u;
}

void ApplyFreeCamera() {
  const bool wanted = FreeCamera();
  if (wanted == g_free_camera_applied) return;
  const uint32_t world = ResolveWorld(256u);
  if (world == 0u) return;
  const uint32_t count = std::min<uint32_t>(CallGuest(kCameraCount, {world}), 4u);
  if (count == 0u) return;
  for (uint32_t i = 0; i < count; ++i) {
    if (wanted) {
      const uint32_t ctrl = CallGuest(kCameraController, {world, i});
      if (ctrl != 0u) CallGuest(kCameraSetMode, {ctrl, kFreeCameraMode});
    } else {
      const uint32_t player_ctrl = CallGuest(kCameraPlayerController, {world, i});
      if (player_ctrl != 0u) CallGuest(kCameraResetToPlayer, {player_ctrl});
    }
  }
  g_free_camera_applied = wanted;
  diagnostics::RecordEvent("cheat.applied",
                           {{"name", "cheat_free_camera"}, {"enabled", wanted ? "1" : "0"}});
}

void ApplyTimeOfDay(double delta_seconds) {
  static double written = -1.0;
  const double held = TimeOfDaySeconds();
  const double day_minutes = DayLengthMinutes();
  if (held < 0.0 && day_minutes == 0.0) {
    written = -1.0;
    return;
  }
  const uint32_t world = ResolveWorld(kWorldTimeOfDayOffset + 4u);
  const uint32_t clock =
      world ? LoadPointer(world + kWorldTimeOfDayOffset, kTimeOfDayScriptHoldOffset + 1u) : 0u;
  if (!clock || Load8(clock + kTimeOfDayScriptHoldOffset) != 0u) {
    written = -1.0;
    return;
  }
  double seconds = held;
  if (held < 0.0) {
    if (day_minutes < 0.0) {
      const std::time_t now = std::time(nullptr);
      std::tm local{};
#if defined(_WIN32)
      localtime_s(&local, &now);
#else
      localtime_r(&now, &local);
#endif
      seconds = local.tm_hour * 3600.0 + local.tm_min * 60.0 + local.tm_sec;
    } else {
      const double current = LoadF32(clock + kTimeOfDaySecondsOffset);
      double drift = std::fabs(current - written);
      drift = std::min(drift, kSecondsPerDay - drift);
      if (written < 0.0 || !std::isfinite(current) || drift > 900.0) {
        written = std::isfinite(current) ? std::clamp(current, 0.0, kSecondsPerDay) : 0.0;
      }
      seconds = std::fmod(
          written + std::max(delta_seconds, 0.0) * kSecondsPerDay / (day_minutes * 60.0),
          kSecondsPerDay);
    }
  }
  written = seconds;
  StoreF32(clock + kTimeOfDaySecondsOffset, static_cast<float>(seconds));
}

void ApplyPendingCredits() {
  if (g_credits_retry_steps > 0u) {
    --g_credits_retry_steps;
    return;
  }
  if (!CreditsPending()) return;
  const CreditsChange change = TakeCredits();
  if (change.set < 0 && change.add == 0) return;

  const uint32_t holder = LoadPointer(kGameHolder, kHolderUserOffset + 4u);
  const uint32_t user = holder ? Load32(holder + kHolderUserOffset) : 0u;
  const uint32_t profile = user ? CallGuest(kProfileFromUser, {user}) : 0u;
  if (!profile || !Readable(profile + kProfileLoadedOffset, 1u) ||
      !Load8(profile + kProfileLoadedOffset)) {
    ReturnCredits(change);
    g_credits_retry_steps = 30u;
    return;
  }
  const uint32_t previous = CallGuest(kProfileCredits, {profile});
  const int64_t base = change.set >= 0 ? change.set : int64_t(previous);
  const int64_t target = std::clamp<int64_t>(base + change.add, 0, kMaximumCredits);
  CallGuest(kProfileSetCredits, {profile, static_cast<uint32_t>(target)});
  const uint32_t value = CallGuest(kProfileCredits, {profile});
  CreditsApplied(change, previous, value);
}

void ApplyPendingFame() {
  if (g_fame_retry_steps > 0u) {
    --g_fame_retry_steps;
    return;
  }
  const uint32_t amount = TakePendingFame();
  if (amount == 0u) return;

  if (!dlc::GameModeReady()) {
    ReturnPendingFame(amount);
    g_fame_retry_steps = 30u;
    return;
  }
  const uint32_t world = ResolveWorld(232u);
  if (world == 0u) {
    ReturnPendingFame(amount);
    g_fame_retry_steps = 30u;
    return;
  }
  const uint32_t fame_mgr = CallGuest(kGetPlayerFameManager, {world, 0u});
  if (!Readable(fame_mgr, 4u)) {
    ReturnPendingFame(amount);
    g_fame_retry_steps = 30u;
    return;
  }
  const uint32_t vtable = Load32(fame_mgr);
  if (!Readable(vtable + kFameAddVtableOffset, 4u)) {
    ReturnPendingFame(amount);
    g_fame_retry_steps = 30u;
    return;
  }
  const uint32_t add_fn = Load32(vtable + kFameAddVtableOffset);
  auto* memory = rex::system::kernel_state()->memory();
  const uint32_t scratch = memory->SystemHeapAlloc(128u, 16u);
  if (scratch == 0u) {
    ReturnPendingFame(amount);
    g_fame_retry_steps = 30u;
    return;
  }
  auto* host = static_cast<uint8_t*>(memory->TranslateVirtual(scratch));
  std::memset(host, 0, 128u);
  const uint32_t ret_buf = scratch;
  const uint32_t str_buf = scratch + 16u;
  // Verified 24-byte Xbox 360 MSVC std::string SSO layout (sub_824179C8 /
  // sub_82421330): +0 inline char[16], +16 u32 size, +20 u32 capacity (< 16
  // means inline SSO so sub_82421330 releases without touching the heap).
  static constexpr char kReason[] = "LiveCheat";
  constexpr uint32_t kReasonLen = sizeof(kReason) - 1u;
  std::memcpy(host + 16u, kReason, sizeof(kReason));
  Store32(str_buf + 16u, kReasonLen);
  Store32(str_buf + 20u, 15u);

  CallGuest(add_fn, {ret_buf, fame_mgr, str_buf, amount});
  CallGuest(kReleaseResourcePtr, {ret_buf});
  memory->SystemHeapFree(scratch);
  diagnostics::RecordEvent("cheat.applied",
                           {{"name", "cheat_add_fame"},
                            {"value", fmt::format("{}", amount)},
                            {"when", "live"}});
}

void ApplyPendingWristband() {
  if (g_wristband_retry_steps > 0u) {
    --g_wristband_retry_steps;
    return;
  }
  const auto level = TakePendingWristbandLevel();
  if (!level) return;

  if (!dlc::GameModeReady() || !Readable(kProfileHolder, 4u)) {
    ReturnPendingWristbandLevel(*level);
    g_wristband_retry_steps = 30u;
    return;
  }
  const uint32_t holder = Load32(kProfileHolder);
  if (holder == 0u) {
    ReturnPendingWristbandLevel(*level);
    g_wristband_retry_steps = 30u;
    return;
  }
  const uint32_t profile = CallGuest(kGetProfile, {holder});
  if (!Readable(profile, 4u)) {
    ReturnPendingWristbandLevel(*level);
    g_wristband_retry_steps = 30u;
    return;
  }
  const uint32_t vtable = Load32(profile);
  if (!Readable(vtable + kProfileTreeVtableOffset, 4u)) {
    ReturnPendingWristbandLevel(*level);
    g_wristband_retry_steps = 30u;
    return;
  }
  const uint32_t tree = CallGuest(Load32(vtable + kProfileTreeVtableOffset), {profile});
  if (tree == 0u) {
    ReturnPendingWristbandLevel(*level);
    g_wristband_retry_steps = 30u;
    return;
  }
  auto* memory = rex::system::kernel_state()->memory();
  const uint32_t val_buf = memory->SystemHeapAlloc(64u, 16u);
  if (val_buf == 0u) {
    ReturnPendingWristbandLevel(*level);
    g_wristband_retry_steps = 30u;
    return;
  }
  std::memset(memory->TranslateVirtual(val_buf), 0, 64u);
  CallGuest(kMakeUInt32Value, {val_buf, *level});
  CallGuest(kSetValueTreePath, {tree, kWristbandPathLiteral, val_buf});
  CallGuest(kDestroyValue, {val_buf});
  memory->SystemHeapFree(val_buf);
  diagnostics::RecordEvent("cheat.applied",
                           {{"name", "cheat_set_wristband"},
                            {"value", fmt::format("{}", *level)},
                            {"when", "live"}});
}

uint32_t ResolveRaceFeatComponent() {
  // FH2 TU2: 0x834467D8 is a direct global CRaceFeatComponent* pointer.
  return LoadPointer(kRaceFeatSingleton, kFeatChainMultOffset + 4u);
}

void ApplySkillChainCheats(bool endless) {
  const auto boost = TakePendingSkillChainBoost();
  if (!boost && !endless) return;
  if (!dlc::GameModeReady()) return;

  const uint32_t feat = ResolveRaceFeatComponent();
  if (feat == 0u) return;

  if (boost) {
    const int32_t cur_pts = LoadS32(feat + kFeatChainPointsOffset);
    const float cur_mult = LoadF32(feat + kFeatChainMultOffset);
    const int32_t next_pts =
        std::clamp<int32_t>(std::max<int32_t>(cur_pts, 0) + boost->add_points, 0, 9'999'999);
    const float next_mult =
        std::max(std::isfinite(cur_mult) ? cur_mult : 1.0f, boost->min_multiplier);
    Store32(feat + kFeatChainPointsOffset, static_cast<uint32_t>(next_pts));
    StoreF32(feat + kFeatChainMultOffset, next_mult);
    diagnostics::RecordEvent("cheat.applied",
                             {{"name", "cheat_skill_chain_boost"},
                              {"points", fmt::format("{}", next_pts)},
                              {"mult", fmt::format("{:.1f}", next_mult)}});
  }

  if (endless) {
    const int32_t cur_pts = LoadS32(feat + kFeatChainPointsOffset);
    if (cur_pts > 0) {
      const uint32_t begin = Load32(feat + kFeatPendingBegin);
      const uint32_t end = Load32(feat + kFeatPendingEnd);
      if (end > begin && (end - begin) % kFeatPendingStride == 0u &&
          (end - begin) <= 64u * kFeatPendingStride && Readable(begin, end - begin)) {
        for (uint32_t p = begin; p < end; p += kFeatPendingStride) {
          const float remaining = LoadF32(p + kFeatPendingTimerOffset);
          if (std::isfinite(remaining) && remaining > 0.0f && remaining < 4.0f) {
            StoreF32(p + kFeatPendingTimerOffset, 4.0f);
          }
        }
      }
    }
  }
}

bool IsVerifiedCarPresentationVtable(uint32_t vtbl) {
  return vtbl == kCarPresentationBaseVtable || vtbl == kCarPresentationSubVtable;
}

uint32_t ResolveCarPresentation(uint32_t car) {
  if (!Readable(car + kCarPresentationInterfaceOffset, 4u)) return 0u;
  uint32_t iface = Load32(car + kCarPresentationInterfaceOffset);
  if (!Readable(iface, 8u)) return 0u;
  uint32_t vtbl = Load32(iface);
  if (vtbl == kCarPresentationWrapperVtable) {
    iface = Load32(iface + 4u);
    if (!Readable(iface, 8u)) return 0u;
    vtbl = Load32(iface);
  }
  if (!IsVerifiedCarPresentationVtable(vtbl)) return 0u;
  return Readable(iface, kPresCarModelOffset + 4u) ? iface : 0u;
}

uint32_t ResolveVerifiedCarModel(uint32_t car, uint32_t pres) {
  if (pres == 0u || !Readable(pres + kPresCarModelOffset, 4u) ||
      !Readable(car + kCarIdOffset, 4u)) {
    return 0u;
  }
  const uint32_t car_model = Load32(pres + kPresCarModelOffset);
  if (car_model == 0u || !Readable(car_model, 33000u)) return 0u;
  const uint32_t car_id = Load32(car + kCarIdOffset);
  if (Load32(car_model + kCarModelCarIdOffset) != car_id) return 0u;
  return car_model;
}

void WashCar(uint32_t car, uint32_t car_model) {
  if (car_model == 0u) return;
  if (Readable(car + kCarDirtFallbackOffset, 8u)) {
    StoreF32(car + kCarDirtFallbackOffset, 0.0f);
    StoreF32(car + kCarDirtSecondaryOffset, 0.0f);
  }
  if (Readable(car_model + kCarModelDirtOffset, 4u)) {
    StoreF32(car_model + kCarModelDirtOffset, 0.0f);
  }
}

void RepairCar(uint32_t pres, uint32_t car_model) {
  if (pres == 0u || car_model == 0u) return;
  // Clear glass_broken (+30), raw part damage (+256), and car_model+992 flag.
  // Never clobber +28 (detached physics state).
  if (Readable(car_model + kCarModelPartsBeginOffset, 8u)) {
    const uint32_t begin = Load32(car_model + kCarModelPartsBeginOffset);
    const uint32_t end = Load32(car_model + kCarModelPartsEndOffset);
    if (end > begin && (end - begin) % 8u == 0u && (end - begin) <= 256u * 8u &&
        Readable(begin, end - begin)) {
      for (uint32_t slot = begin; slot < end; slot += 8u) {
        const uint32_t part = Load32(slot);
        if (part == 0u || !Readable(part, kCarPartRawDamageOffset + 4u)) continue;
        Store8(part + kCarPartGlassBrokenOffset, 0u);
        StoreF32(part + kCarPartRawDamageOffset, 0.0f);
      }
    }
  }
  Store8(car_model + kCarModelHasDamageOffset, 0u);

  // Retail 10x10x10 visual deformation voxel buffer ([pres + 5228], 32,000 B,
  // in Xbox 360 physical GPU memory >= 0xA0000000). Verify car-space AABB and
  // physical GPU address range before zeroing any non-zero floats.
  const float bmin[3] = {LoadF32(car_model + kCarModelAabbMinOffset),
                         LoadF32(car_model + kCarModelAabbMinOffset + 4u),
                         LoadF32(car_model + kCarModelAabbMinOffset + 8u)};
  const float bmax[3] = {LoadF32(car_model + kCarModelAabbMaxOffset),
                         LoadF32(car_model + kCarModelAabbMaxOffset + 4u),
                         LoadF32(car_model + kCarModelAabbMaxOffset + 8u)};
  const bool valid_aabb = std::isfinite(bmin[0]) && std::isfinite(bmax[0]) &&
                          (bmax[0] - bmin[0]) > 0.2f && (bmax[0] - bmin[0]) < 12.0f &&
                          (bmax[1] - bmin[1]) > 0.2f && (bmax[1] - bmin[1]) < 12.0f &&
                          (bmax[2] - bmin[2]) > 0.2f && (bmax[2] - bmin[2]) < 16.0f;
  if (valid_aabb && Readable(pres + kPresVoxelGridOffset, 4u)) {
    const uint32_t vox = Load32(pres + kPresVoxelGridOffset);
    if (vox >= kXboxPhysicalGpuBase && Readable(vox, kPresVoxelGridBytes)) {
      auto* words = reinterpret_cast<uint32_t*>(
          rex::system::kernel_state()->memory()->TranslateVirtual(vox));
      bool any_nonzero = false;
      for (size_t i = 0; i < kPresVoxelGridBytes / sizeof(uint32_t); ++i) {
        if ((words[i] & 0xFFFF7FFFu) != 0u) {
          any_nonzero = true;
          break;
        }
      }
      if (any_nonzero) {
        std::memset(words, 0, kPresVoxelGridBytes);
      }
    }
  }
}

void ApplyVehicleCheats(const std::optional<VehicleActionRequest>& action, bool no_damage,
                        bool always_clean, bool freeze_ai, bool freeze_player) {
  if (!freeze_player) {
    g_frozen_active = false;
    g_frozen_car = 0;
  }
  if (!action && !no_damage && !always_clean && !freeze_ai && !freeze_player) {
    return;
  }
  const uint32_t world = ResolveWorld(kWorldCarsEnd + 4u);
  if (world == 0u) return;

  const uint32_t session = LoadPointer(world + kWorldSessionOffset, kSessionGameModeOffset + 4u);
  if (session == 0u) return;
  const uint32_t game_mode = Load32(session + kSessionGameModeOffset);
  if (game_mode != 3u && game_mode != 17u && game_mode != 18u && game_mode != 20u) {
    return;
  }

  const uint32_t begin = Load32(world + kWorldCarsBegin);
  const uint32_t end = Load32(world + kWorldCarsEnd);
  if (end <= begin || (end - begin) % 4u != 0u || (end - begin) > 64u * 4u ||
      !Readable(begin, end - begin)) {
    return;
  }

  for (uint32_t slot = begin; slot < end; slot += 4u) {
    const uint32_t car = Load32(slot);
    if (car == 0u || !Readable(car, 12568u)) continue;
    const uint32_t dyn = LoadPointer(car + kCarDynamicsOffset, 4096u);
    if (dyn <= kDynamicsToBodyDelta) continue;
    const uint32_t body = dyn - kDynamicsToBodyDelta;
    if (!Readable(body, kBodyCheckSize)) continue;

    const uint32_t driver_type = Load32(car + kCarDriverTypeOffset);
    const bool is_player = (driver_type == 0u);

    if (is_player) {
      const bool do_repair =
          no_damage || (action && action->action == VehicleAction::kRepairAndWash);
      const bool do_wash =
          always_clean || (action && action->action == VehicleAction::kRepairAndWash);
      if (do_repair || do_wash) {
        const uint32_t pres = ResolveCarPresentation(car);
        const uint32_t car_model = ResolveVerifiedCarModel(car, pres);
        if (car_model != 0u) {
          if (do_wash) WashCar(car, car_model);
          if (do_repair) RepairCar(pres, car_model);
          if (action && action->action == VehicleAction::kRepairAndWash) {
            diagnostics::RecordEvent("cheat.applied", {{"name", "cheat_repair_and_wash"}});
          }
        }
      }

      if (action && action->action == VehicleAction::kSpeedBoost) {
        float fx = LoadF32(body + kBodyBasisRzOffset);
        float fy = LoadF32(body + kBodyBasisRzOffset + 4u);
        float fz = LoadF32(body + kBodyBasisRzOffset + 8u);
        const float flen = std::sqrt(fx * fx + fy * fy + fz * fz);
        if (std::isfinite(flen) && flen > 0.01f) {
          fx /= flen;
          fy /= flen;
          fz /= flen;
          float vx = LoadF32(body + kBodyLinearVelOffset) + fx * action->param;
          float vy = LoadF32(body + kBodyLinearVelOffset + 4u) + fy * action->param;
          float vz = LoadF32(body + kBodyLinearVelOffset + 8u) + fz * action->param;
          const float speed = std::sqrt(vx * vx + vy * vy + vz * vz);
          constexpr float kMaxSpeedMps = 135.0f;
          if (std::isfinite(speed) && speed > kMaxSpeedMps) {
            const float scale = kMaxSpeedMps / speed;
            vx *= scale;
            vy *= scale;
            vz *= scale;
          }
          StoreF32(body + kBodyLinearVelOffset, vx);
          StoreF32(body + kBodyLinearVelOffset + 4u, vy);
          StoreF32(body + kBodyLinearVelOffset + 8u, vz);
          diagnostics::RecordEvent("cheat.applied",
                                   {{"name", "cheat_speed_boost"},
                                    {"delta_mps", fmt::format("{:.1f}", action->param)}});
        }
      } else if (action && action->action == VehicleAction::kInstantStop) {
        StoreF32(body + kBodyLinearVelOffset, 0.0f);
        StoreF32(body + kBodyLinearVelOffset + 4u, 0.0f);
        StoreF32(body + kBodyLinearVelOffset + 8u, 0.0f);
        diagnostics::RecordEvent("cheat.applied", {{"name", "cheat_instant_stop"}});
      } else if (action && action->action == VehicleAction::kFlipUnstick) {
        const float py = LoadF32(body + kBodyCgPosOffset + 4u);
        if (std::isfinite(py)) {
          StoreF32(body + kBodyCgPosOffset + 4u, py + 1.8f);
        }
        StoreF32(body + kBodyLinearVelOffset, 0.0f);
        StoreF32(body + kBodyLinearVelOffset + 4u, 0.0f);
        StoreF32(body + kBodyLinearVelOffset + 8u, 0.0f);
        float fx = LoadF32(body + kBodyBasisRzOffset);
        float fz = LoadF32(body + kBodyBasisRzOffset + 8u);
        const float hlen = std::sqrt(fx * fx + fz * fz);
        if (std::isfinite(hlen) && hlen > 0.01f) {
          fx /= hlen;
          fz /= hlen;
        } else {
          fx = 0.0f;
          fz = 1.0f;
        }
        StoreF32(body + kBodyBasisRxOffset, fz);
        StoreF32(body + kBodyBasisRxOffset + 4u, 0.0f);
        StoreF32(body + kBodyBasisRxOffset + 8u, -fx);
        StoreF32(body + kBodyBasisRyOffset, 0.0f);
        StoreF32(body + kBodyBasisRyOffset + 4u, 1.0f);
        StoreF32(body + kBodyBasisRyOffset + 8u, 0.0f);
        StoreF32(body + kBodyBasisRzOffset, fx);
        StoreF32(body + kBodyBasisRzOffset + 4u, 0.0f);
        StoreF32(body + kBodyBasisRzOffset + 8u, fz);
        diagnostics::RecordEvent("cheat.applied", {{"name", "cheat_flip_unstick"}});
      }

      if (freeze_player) {
        if (!g_frozen_active || g_frozen_car != car) {
          g_frozen_pos = {LoadF32(body + kBodyCgPosOffset),
                          LoadF32(body + kBodyCgPosOffset + 4u),
                          LoadF32(body + kBodyCgPosOffset + 8u)};
          g_frozen_car = car;
          g_frozen_active = true;
        }
        StoreF32(body + kBodyCgPosOffset, g_frozen_pos[0]);
        StoreF32(body + kBodyCgPosOffset + 4u, g_frozen_pos[1]);
        StoreF32(body + kBodyCgPosOffset + 8u, g_frozen_pos[2]);
        StoreF32(body + kBodyLinearVelOffset, 0.0f);
        StoreF32(body + kBodyLinearVelOffset + 4u, 0.0f);
        StoreF32(body + kBodyLinearVelOffset + 8u, 0.0f);
      }
    } else if (freeze_ai) {
      StoreF32(body + kBodyLinearVelOffset, 0.0f);
      StoreF32(body + kBodyLinearVelOffset + 4u, 0.0f);
      StoreF32(body + kBodyLinearVelOffset + 8u, 0.0f);
    }
  }
}

}  // namespace

void UpdateLiveActions(double delta_seconds) {
  if (!Enabled()) {
    g_frozen_active = false;
    g_frozen_car = 0;
    if (g_free_camera_applied) {
      const dlc::ScopedReadablePageCache page_cache;
      ApplyFreeCamera();
    }
    return;
  }
  const bool need_camera = FreeCamera() != g_free_camera_applied;
  const bool need_tod = TimeOfDaySeconds() >= 0.0 || DayLengthMinutes() != 0.0;
  const bool need_credits = CreditsPending();
  const bool need_fame = FamePending();
  const bool need_wristband = WristbandPending();
  const bool need_skill = SkillChainBoostPending() || EndlessSkillChain();
  const bool need_vehicle = VehicleActionPending() || NoDamage() || AlwaysClean() ||
                            FreezeAiCars() || FreezePlayerCar();
  if (!need_camera && !need_tod && !need_credits && !need_fame && !need_wristband &&
      !need_skill && !need_vehicle) {
    return;
  }
  const dlc::ScopedReadablePageCache page_cache;
  if (need_camera) ApplyFreeCamera();
  if (need_tod) ApplyTimeOfDay(delta_seconds);
  if (need_credits) ApplyPendingCredits();
  if (need_fame) ApplyPendingFame();
  if (need_wristband) ApplyPendingWristband();
  if (need_skill) ApplySkillChainCheats(EndlessSkillChain());
  if (need_vehicle) {
    const auto action = TakePendingVehicleAction();
    ApplyVehicleCheats(action, NoDamage(), AlwaysClean(), FreezeAiCars(), FreezePlayerCar());
  }
}

}  // namespace lavender_shift::cheats
