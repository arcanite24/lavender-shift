#include "cheats_map.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_set>

#include <fmt/format.h>

#include <rex/cvar.h>
#include <rex/memory.h>
#include <rex/ppc/context.h>
#include <rex/system/function_dispatcher.h>
#include <rex/system/kernel_state.h>
#include <rex/system/thread_state.h>
#include <rex/system/xmemory.h>

#include "cheats.h"
#include "cheats_travel.h"
#include "diagnostics.h"
#include "dlc_treasure_map.h"

REXCVAR_DEFINE_BOOL(cheat_show_collectibles, false, "Cheats",
                    "Show the reward boards and barn finds not yet found on the map and "
                    "minimap, with the title's own markers (found ones keep their collected "
                    "marker)")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);

REXCVAR_DEFINE_STRING(cheat_gps_destination, "", "Cheats",
                      "Set a GPS destination once in free roam as x,y,z in world metres; "
                      "an empty string leaves the route alone")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_STRING(cheat_saved_destination, "", "Cheats",
                      "Saved map destination as x,y,z in world metres, for the trainer's GPS action")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_STRING(cheat_teleport_destination, "", "Cheats",
                      "Travel once to the nearest road at x,y,z in world metres. Open the map "
                      "first; the request expires after 10 seconds")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);

// FH2 TU2 collectibles, GPS, and map fast-travel hooks (all addresses/offsets
// verified directly from default_tu2_ghidra.pe and generated TU2 PPC):
// - World: slot = sub_8248F578([0x83422224], 0); world = [slot] (NEVER FH1 [[[holder]+4]+4]).
// - Components: sub_827432B0() == [[[0x83422224] + 4] + 116].
// - CActivityComponent slot index 0x834467AC; activities vector at +36/+40 (+32 vs FH1).
// - CActivityFlyers (Reward Boards) vt 0x8209EBD4: +56 marker, +96 found_marker,
//   +136 gameplay obj (+112 pos), +140 smashed, +148 CFlyerState* (+44 smashed).
// - CActivityBarnFind vt 0x8209E93C: +9 discovered, +112 pos, +336 marker (+16),
//   +376 found_marker (+16), +440 CBarnFindState* (+44 discovered, +45 collected,
//   +56 status: 3 not spawned, 4 pending, 5 spawned), +529 collected (+16).
// - SatNav index 0x83446998; destination-locked byte at satnav + 768 (+4 vs FH1 +764).
// - Road-graph index 0x834469D0; find_road_point = 0x82B19A90(0, pos_ptr);
//   gps.set_position_action = 0x82ABEFF0(action, 0, 0).
// - MapTravelGate 0x829659D8 (r11/r30/r31), MapTravelInput 0x82971930 (r20/r31),
//   MapTravelMarker 0x82971944 (r3/r20/r31): hovered marker register is r20 (NOT r21!).
//   FH2 computes travel cost via sub_829659F8(map) rather than map+444.
namespace {

constexpr uint32_t kWorldHolder = 0x83422224u;
constexpr uint32_t kWorldOf = 0x8248F578u;
constexpr uint32_t kHolderHandle = 4u;
constexpr uint32_t kHandleComponents = 116u;
constexpr uint32_t kWorldComponentsFn = 0x827432B0u;

constexpr uint32_t kActivityManagerIndex = 0x834467ACu;
constexpr uint32_t kManagerBegin = 36u;
constexpr uint32_t kManagerEnd = 40u;

constexpr uint32_t kActivityRevealed = 8u;
constexpr uint32_t kActivityName = 16u;
constexpr uint32_t kHandleEntity = 4u;
constexpr uint32_t kEntityOnMap = 52u;

// CActivityFlyers (Reward Boards, vt 0x8209EBD4).
constexpr uint32_t kFlyerVtable = 0x8209EBD4u;
constexpr uint32_t kFlyerMarker = 56u;
constexpr uint32_t kFlyerFoundMarker = 96u;
constexpr uint32_t kFlyerObject = 136u;
constexpr uint32_t kFlyerSmashed = 140u;
constexpr uint32_t kFlyerState = 148u;
constexpr uint32_t kFlyerStateSmashed = 44u;

// CActivityBarnFind (vt 0x8209E93C; verified in sub_82A1B650 & sub_82A431C0).
constexpr uint32_t kBarnFindVtable = 0x8209E93Cu;
constexpr uint32_t kBarnFindDiscovered = 9u;
constexpr uint32_t kBarnFindPosition = 112u;
constexpr uint32_t kBarnFindMarker = 336u;
constexpr uint32_t kBarnFindFoundMarker = 376u;
constexpr uint32_t kBarnFindState = 440u;
constexpr uint32_t kBarnFindCollected = 529u;
constexpr uint32_t kBarnFindStateDiscovered = 44u;
constexpr uint32_t kBarnFindStateCollected = 45u;
constexpr uint32_t kBarnFindStateStatus = 56u;
constexpr uint32_t kBarnFindNotSpawned = 3u;
constexpr uint32_t kBarnFindSpawnPending = 4u;

constexpr uint32_t kCollectiblesLive = 0x82A34260u;
constexpr uint32_t kMarkerShow = 0x82A67050u;
constexpr uint32_t kMarkerRemove = 0x82A69570u;
constexpr uint32_t kBarnFindShowLocation = 0x82A1B650u;

// GPS & Fast Travel.
constexpr uint32_t kSatNavIndex = 0x83446998u;
constexpr uint32_t kSatNavDestinationLocked = 768u;  // +4 vs FH1 (+764)
constexpr uint32_t kRoadGraphIndex = 0x834469D0u;
constexpr uint32_t kSetGpsPositionAction = 0x82ABEFF0u;
constexpr uint32_t kFindRoadPoint = 0x82B19A90u;
constexpr uint32_t kMapRoadPointOffset = 576u;
constexpr uint32_t kMapTravelInputOffset = 426u;

constexpr size_t kReadablePageSlots = 256;
constexpr size_t kReadablePageProbeLimit = 8;
thread_local bool g_pass_active = false;
thread_local std::array<uintptr_t, kReadablePageSlots> g_readable_pages{};

struct PassPageCache {
  PassPageCache() {
    g_readable_pages.fill(0);
    g_pass_active = true;
  }
  ~PassPageCache() {
    g_pass_active = false;
    g_readable_pages.fill(0);
  }
};

bool HostPageReadable(const void* host, size_t page_size) {
  if (!g_pass_active) return rex::memory::IsHostReadable(host);
  const uintptr_t page = reinterpret_cast<uintptr_t>(host) / page_size + 1;
  const size_t start = (page ^ (page >> 8)) & (kReadablePageSlots - 1);
  for (size_t probe = 0; probe < kReadablePageProbeLimit; ++probe) {
    uintptr_t& slot = g_readable_pages[(start + probe) & (kReadablePageSlots - 1)];
    if (slot == page) return true;
    if (slot == 0) {
      if (!rex::memory::IsHostReadable(host)) return false;
      slot = page;
      return true;
    }
  }
  return rex::memory::IsHostReadable(host);
}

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
    if (!HostPageReadable(host, page_size)) {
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

float LoadF32(uint32_t address) { return std::bit_cast<float>(Load32(address)); }

void Store32(uint32_t address, uint32_t value) {
  auto* base = rex::system::kernel_state()->memory()->virtual_membase();
  *rex::memory::GuestPtr<rex::be_u32*>(base, address) = value;
}

void Store8(uint32_t address, uint8_t value) {
  auto* base = rex::system::kernel_state()->memory()->virtual_membase();
  *rex::memory::GuestPtr<uint8_t*>(base, address) = value;
}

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

std::string ActivityName(uint32_t activity) {
  const uint32_t capacity = Load32(activity + kActivityName + 20u);
  const uint32_t length = std::min<uint32_t>(Load32(activity + kActivityName + 16u), 64u);
  const uint32_t text = capacity >= 16u ? LoadPointer(activity + kActivityName, length + 1u)
                                        : activity + kActivityName;
  if (text == 0u || !Readable(text, length)) return {};
  std::string name;
  for (uint32_t i = 0; i < length; ++i) name.push_back(char(Load8(text + i)));
  return name;
}

uint32_t ActivityManager() {
  const uint32_t holder = LoadPointer(kWorldHolder, kHolderHandle + 4u);
  const uint32_t handle = holder ? LoadPointer(holder + kHolderHandle, kHandleComponents + 4u) : 0u;
  const uint32_t components = handle ? LoadPointer(handle + kHandleComponents, 4u) : 0u;
  const uint32_t array = components ? LoadPointer(components, 4u) : 0u;
  if (!array || !Readable(kActivityManagerIndex, 4u)) return 0u;
  const uint32_t index = Load32(kActivityManagerIndex);
  if (index > 4096u) return 0u;
  return LoadPointer(array + 4u * index, kManagerEnd + 4u);
}

bool HasEntity(uint32_t handle) {
  return LoadPointer(handle + kHandleEntity, kEntityOnMap + 1u) != 0u;
}

bool EntityOnMap(uint32_t handle) {
  const uint32_t entity = LoadPointer(handle + kHandleEntity, kEntityOnMap + 1u);
  return entity != 0u && Load8(entity + kEntityOnMap) != 0u;
}

struct Collectible {
  bool flyer = false;
  bool found = false;
  bool revealed = false;
  uint32_t status = 0;
  uint32_t marker = 0;
  uint32_t found_marker = 0;
};

std::optional<Collectible> Inspect(uint32_t activity) {
  if (!Readable(activity, kActivityRevealed + 1u)) return std::nullopt;
  const uint32_t vtable = Load32(activity);
  Collectible item;
  item.revealed = Load8(activity + kActivityRevealed) != 0u;
  if (vtable == kFlyerVtable) {
    if (!Readable(activity, kFlyerState + 4u)) return std::nullopt;
    const uint32_t state = LoadPointer(activity + kFlyerState, kFlyerStateSmashed + 1u);
    item.flyer = true;
    item.found = Load8(activity + kFlyerSmashed) != 0u ||
                 (state && Load8(state + kFlyerStateSmashed) != 0u);
    item.marker = activity + kFlyerMarker;
    item.found_marker = activity + kFlyerFoundMarker;
    return item;
  }
  if (vtable == kBarnFindVtable) {
    if (!Readable(activity, kBarnFindCollected + 1u)) return std::nullopt;
    const uint32_t state = LoadPointer(activity + kBarnFindState, kBarnFindStateStatus + 4u);
    item.status = state ? Load32(state + kBarnFindStateStatus) : 0u;
    item.found = Load8(activity + kBarnFindDiscovered) != 0u ||
                 Load8(activity + kBarnFindCollected) != 0u ||
                 (state && (Load8(state + kBarnFindStateDiscovered) != 0u ||
                            Load8(state + kBarnFindStateCollected) != 0u));
    item.marker = activity + kBarnFindMarker;
    item.found_marker = activity + kBarnFindFoundMarker;
    return item;
  }
  return std::nullopt;
}

struct Census {
  uint32_t flyers = 0, flyers_found = 0, barn_finds = 0, barn_finds_found = 0;
  bool operator==(const Census&) const = default;
};

std::unordered_set<uint32_t> g_added;
uint32_t g_added_list = 0;

void LogCollectible(uint32_t activity, const Collectible& item) {
  const uint32_t object = item.flyer ? LoadPointer(activity + kFlyerObject, 128u) : 0u;
  const uint32_t position =
      item.flyer ? (object ? object + 112u : 0u) : activity + kBarnFindPosition;
  lavender_shift::diagnostics::RecordEvent(
      "cheat.collectible",
      {{"kind", item.flyer ? "reward_board" : "barn_find"},
       {"name", ActivityName(activity)},
       {"x", position ? fmt::format("{:.1f}", LoadF32(position)) : ""},
       {"y", position ? fmt::format("{:.1f}", LoadF32(position + 4u)) : ""},
       {"z", position ? fmt::format("{:.1f}", LoadF32(position + 8u)) : ""},
       {"found", item.found ? "1" : "0"},
       {"status", item.flyer ? "" : fmt::format("{}", item.status)},
       {"revealed", item.revealed ? "1" : "0"},
       {"marker_on_map", EntityOnMap(item.marker) ? "1" : "0"},
       {"found_marker_on_map", EntityOnMap(item.found_marker) ? "1" : "0"}});
}

void SyncMarkers(bool show, bool log) {
  static Census logged;
  const PassPageCache pages;
  const uint32_t manager = ActivityManager();
  if (manager == 0u) return;
  const uint32_t begin = Load32(manager + kManagerBegin);
  const uint32_t end = Load32(manager + kManagerEnd);
  if (end < begin || (end - begin) % 4u != 0u || (end - begin) > 4u * 4096u ||
      !Readable(begin, end - begin)) {
    return;
  }
  if (begin != g_added_list) {
    g_added.clear();
    g_added_list = begin;
  }
  const bool live = show && lavender_shift::dlc::GameModeReady() &&
                    (CallGuest(kCollectiblesLive, {0u}) & 0xFFu) != 0u;
  Census census;
  uint32_t shown = 0, removed = 0;
  for (uint32_t slot = begin; slot < end; slot += 4u) {
    const uint32_t activity = LoadPointer(slot, kActivityRevealed + 1u);
    if (activity == 0u) continue;
    const auto item = Inspect(activity);
    if (!item) continue;
    (item->flyer ? census.flyers : census.barn_finds) += 1u;
    (item->flyer ? census.flyers_found : census.barn_finds_found) += item->found ? 1u : 0u;
    if (!HasEntity(item->marker)) continue;
    const bool on_map = EntityOnMap(item->marker);
    if (item->flyer) {
      const bool eligible = !item->found && !item->revealed;
      if (show && live && eligible && !on_map) {
        CallGuest(kMarkerShow, {item->marker});
        g_added.insert(item->marker);
        ++shown;
      } else if (!show && on_map && g_added.count(item->marker) && eligible) {
        CallGuest(kMarkerRemove, {item->marker});
        ++removed;
      }
    } else {
      const bool eligible = !item->found && !item->revealed &&
                            item->status != kBarnFindNotSpawned &&
                            item->status != kBarnFindSpawnPending;
      if (show && live && eligible && !on_map) {
        CallGuest(kBarnFindShowLocation, {activity, 1u});
        g_added.insert(item->marker);
        ++shown;
      } else if (!show && on_map && g_added.count(item->marker) && eligible) {
        CallGuest(kBarnFindShowLocation, {activity, 0u});
        ++removed;
      }
    }
  }
  if (!show) g_added.clear();
  log = log || (census.flyers + census.barn_finds != 0u && !(census == logged));
  if (log) {
    logged = census;
    for (uint32_t slot = begin; slot < end; slot += 4u) {
      const uint32_t activity = LoadPointer(slot, kActivityRevealed + 1u);
      if (activity == 0u) continue;
      if (const auto item = Inspect(activity)) LogCollectible(activity, *item);
    }
  }
  if (log || shown || removed) {
    lavender_shift::diagnostics::RecordEvent(
        "cheat.collectibles",
        {{"enabled", show ? "1" : "0"},
         {"live", live ? "1" : "0"},
         {"discount_signs", fmt::format("{}", census.flyers)},
         {"discount_signs_found", fmt::format("{}", census.flyers_found)},
         {"barn_finds", fmt::format("{}", census.barn_finds)},
         {"barn_finds_found", fmt::format("{}", census.barn_finds_found)},
         {"shown", fmt::format("{}", shown)},
         {"removed", fmt::format("{}", removed)}});
  }
}

}  // namespace

namespace lavender_shift::cheats {

namespace {

std::mutex g_destination_mutex;
std::optional<Destination> g_map_destination;
std::optional<Destination> g_pending_gps;
std::optional<Destination> g_pending_teleport;
std::atomic<bool> g_gps_queued{false};
std::atomic<bool> g_travel_queued{false};

std::mutex g_travel_mutex;
struct MapTravelRequest {
  uint32_t road = 0;
  uint32_t components = 0;
  std::chrono::steady_clock::time_point expires{};
  uint32_t armed_map = 0;
};
MapTravelRequest g_map_travel;
uint32_t g_observed_map = 0;
bool g_observed_enabled = false;
uint32_t g_overridden_map = 0;

uint32_t Components() {
  const uint32_t holder = LoadPointer(kWorldHolder, kHolderHandle + 4u);
  const uint32_t handle = holder ? LoadPointer(holder + kHolderHandle, kHandleComponents + 4u) : 0u;
  return handle ? LoadPointer(handle + kHandleComponents, 4u) : 0u;
}

uint32_t Component(uint32_t components, uint32_t index_address, uint32_t size) {
  const uint32_t array = LoadPointer(components, 4u);
  if (!array || !Readable(index_address, 4u)) return 0u;
  const uint32_t index = Load32(index_address);
  return index <= 4096u ? LoadPointer(array + 4u * index, size) : 0u;
}

// Verified FH2 TU2 FreeRoam check: slot = sub_8248F578([0x83422224], 0); world = [slot];
// session = [world + 124]; game_mode = [session + 56] == 17.
bool FreeRoam() {
  const uint32_t holder = LoadPointer(kWorldHolder, 8u);
  if (!holder) return false;
  const uint32_t slot = CallGuest(kWorldOf, {holder, 0u});
  const uint32_t world = slot ? LoadPointer(slot, 128u) : 0u;
  const uint32_t session = world ? LoadPointer(world + 124u, 60u) : 0u;
  return session != 0u && Load32(session + 56u) == 17u;
}

std::optional<Destination> RoadPosition(uint32_t road) {
  if (!Readable(road, 20u)) return {};
  const Destination point{LoadF32(road + 4u), LoadF32(road + 8u), LoadF32(road + 12u)};
  return ValidDestination(point) ? std::optional(point) : std::nullopt;
}

void ExecuteGpsDestination(const Destination& point) {
  if (!Enabled() || !FreeRoam()) {
    diagnostics::RecordEvent("cheat.gps", {{"result", "requires_free_roam"}});
    return;
  }
  const uint32_t components = CallGuest(kWorldComponentsFn, {});
  const uint32_t satnav = Component(components, kSatNavIndex, kSatNavDestinationLocked + 2u);
  if (!Component(components, kRoadGraphIndex, 4u) || !satnav) {
    diagnostics::RecordEvent("cheat.gps", {{"result", "managers_unavailable"}});
    return;
  }
  if (Load8(satnav + kSatNavDestinationLocked)) {
    diagnostics::RecordEvent("cheat.gps", {{"result", "destination_locked"}});
    return;
  }
  auto* memory = rex::system::kernel_state()->memory();
  const uint32_t action = memory->SystemHeapAlloc(48u, 16u);
  if (!action) {
    diagnostics::RecordEvent("cheat.gps", {{"result", "allocation_failed"}});
    return;
  }
  std::memset(memory->TranslateVirtual(action), 0, 48u);
  // CSetSatNavDestinationPos reads action+28 (components) and action+32 (vec4 pos).
  Store32(action + 28u, components);
  for (uint32_t i = 0; i < 3u; ++i) {
    Store32(action + 32u + 4u * i, std::bit_cast<uint32_t>(point[i]));
  }
  const bool accepted = (CallGuest(kSetGpsPositionAction, {action, 0u, 0u}) & 0xFFu) != 0u;
  memory->SystemHeapFree(action);
  diagnostics::RecordEvent("cheat.gps", {{"result", accepted ? "accepted" : "rejected"},
                                         {"x", fmt::format("{}", point[0])},
                                         {"y", fmt::format("{}", point[1])},
                                         {"z", fmt::format("{}", point[2])}});
}

void ExecuteTeleportDestination(const Destination& point) {
  const uint32_t components = Components();
  if (!Enabled() || !FreeRoam()) {
    g_travel_queued.store(false, std::memory_order_release);
    diagnostics::RecordEvent("cheat.teleport", {{"result", "requires_free_roam"}});
    return;
  }
  if (!Component(components, kRoadGraphIndex, 4u)) {
    g_travel_queued.store(false, std::memory_order_release);
    diagnostics::RecordEvent("cheat.teleport", {{"result", "managers_unavailable"}});
    return;
  }
  auto* memory = rex::system::kernel_state()->memory();
  const uint32_t position = memory->SystemHeapAlloc(16u, 16u);
  if (!position) {
    g_travel_queued.store(false, std::memory_order_release);
    diagnostics::RecordEvent("cheat.teleport", {{"result", "allocation_failed"}});
    return;
  }
  for (uint32_t i = 0; i < 3u; ++i) {
    Store32(position + 4u * i, std::bit_cast<uint32_t>(point[i]));
  }
  Store32(position + 12u, 0u);
  const uint32_t road = CallGuest(kFindRoadPoint, {0u, position});
  memory->SystemHeapFree(position);
  if (!RoadPosition(road)) {
    g_travel_queued.store(false, std::memory_order_release);
    diagnostics::RecordEvent("cheat.teleport", {{"result", "road_unavailable"}});
    return;
  }
  {
    std::lock_guard lock(g_travel_mutex);
    g_map_travel = {road, components, std::chrono::steady_clock::now() + std::chrono::seconds(10)};
  }
  diagnostics::RecordEvent("cheat.teleport", {{"result", "waiting_for_map"},
                                              {"x", fmt::format("{}", point[0])},
                                              {"y", fmt::format("{}", point[1])},
                                              {"z", fmt::format("{}", point[2])}});
}

}  // namespace

std::optional<Destination> MapDestination() {
  std::lock_guard lock(g_destination_mutex);
  return g_map_destination;
}

bool RequestGpsDestination(const Destination& point) {
  if (!Enabled() || !ValidDestination(point) ||
      g_gps_queued.exchange(true, std::memory_order_acq_rel)) {
    return false;
  }
  std::lock_guard lock(g_destination_mutex);
  g_pending_gps = point;
  return true;
}

bool RequestTeleportDestination(const Destination& point) {
  if (!Enabled() || !ValidDestination(point) ||
      g_travel_queued.exchange(true, std::memory_order_acq_rel)) {
    return false;
  }
  std::lock_guard lock(g_destination_mutex);
  g_pending_teleport = point;
  return true;
}

void UpdateDestinations() {
  // Drain queued GPS/Teleport requests on the simulation thread.
  std::optional<Destination> gps_req;
  std::optional<Destination> teleport_req;
  {
    std::lock_guard lock(g_destination_mutex);
    if (g_pending_gps) {
      gps_req = g_pending_gps;
      g_pending_gps.reset();
    }
    if (g_pending_teleport) {
      teleport_req = g_pending_teleport;
      g_pending_teleport.reset();
    }
  }
  if (gps_req) {
    ExecuteGpsDestination(*gps_req);
    g_gps_queued.store(false, std::memory_order_release);
  }
  if (teleport_req) {
    ExecuteTeleportDestination(*teleport_req);
  }

  static bool reached_free_roam = false;
  if (!reached_free_roam && Enabled()) reached_free_roam = FreeRoam();
  {
    std::lock_guard lock(g_travel_mutex);
    if (g_map_travel.road && (!Enabled() || !FreeRoam() ||
                              std::chrono::steady_clock::now() > g_map_travel.expires ||
                              Components() != g_map_travel.components)) {
      diagnostics::RecordEvent("cheat.teleport", {{"result", "cancelled"}});
      g_map_travel = {};
      g_travel_queued.store(false, std::memory_order_release);
    }
  }
  if (!Enabled() || !reached_free_roam) return;
  const std::string travel = REXCVAR_GET(cheat_teleport_destination);
  if (!travel.empty() && dlc::GameModeReady()) {
    const auto point = ParseDestination(travel);
    if (!point || RequestTeleportDestination(*point)) {
      if (!point) diagnostics::RecordEvent("cheat.teleport", {{"result", "invalid_coordinates"}});
      rex::cvar::SetFlagByName("cheat_teleport_destination", "");
      TeleportDestinationApplied();
    }
  }
  const std::string text = REXCVAR_GET(cheat_gps_destination);
  if (text.empty()) return;
  if (!dlc::GameModeReady()) return;
  const auto point = ParseDestination(text);
  if (point && !RequestGpsDestination(*point)) return;
  if (!point) diagnostics::RecordEvent("cheat.gps", {{"result", "invalid_coordinates"}});
  rex::cvar::SetFlagByName("cheat_gps_destination", "");
  GpsDestinationApplied();
}

bool AllowMapTravel(uint32_t map, bool title_enabled, bool title_admitted) {
  if (!Enabled()) return false;
  const bool readable = Readable(map, kMapRoadPointOffset + 4u);
  std::lock_guard travel_lock(g_travel_mutex);
  g_overridden_map = 0;
  if (map != g_observed_map || title_enabled != g_observed_enabled) {
    g_observed_map = map;
    g_observed_enabled = title_enabled;
    diagnostics::RecordEvent("cheat.map", {{"map", fmt::format("{:08X}", map)},
                                           {"readable", readable ? "1" : "0"},
                                           {"title_enabled", title_enabled ? "1" : "0"},
                                           {"free_roam", FreeRoam() ? "1" : "0"}});
  }
  if (!readable) return false;
  const auto requested = RoadPosition(g_map_travel.road);
  const bool custom =
      requested && g_map_travel.components == Components() && title_enabled && FreeRoam();
  if (custom) Store32(map + kMapRoadPointOffset, g_map_travel.road);
  const auto point = custom ? requested : RoadPosition(Load32(map + kMapRoadPointOffset));
  if (!point) return false;
  {
    std::lock_guard lock(g_destination_mutex);
    g_map_destination = *point;
  }
  // Note: FH2 computes travel cost via sub_829659F8(map) from the profile rather
  // than reading map+444, so we do not touch map+444 here.
  if (custom && g_map_travel.armed_map == map && Load8(map + kMapTravelInputOffset)) {
    diagnostics::RecordEvent("cheat.teleport", {{"result", "native_map_handoff"},
                                                {"road_x", fmt::format("{}", (*point)[0])},
                                                {"road_y", fmt::format("{}", (*point)[1])},
                                                {"road_z", fmt::format("{}", (*point)[2])}});
    g_map_travel = {};
    g_travel_queued.store(false, std::memory_order_release);
  }
  if (!title_enabled || !FreeRoam() || !(custom || FastTravelAnywhere())) return false;
  if (!custom && !title_admitted) g_overridden_map = map;
  return true;
}

bool PrepareMapTravelInput(uint32_t map) {
  std::lock_guard lock(g_travel_mutex);
  g_map_travel.armed_map = 0;
  if (!Enabled() || !FreeRoam() || !Readable(map, kMapRoadPointOffset + 4u)) return false;
  if (g_map_travel.components == Components() && RoadPosition(g_map_travel.road)) {
    Store32(map + kMapRoadPointOffset, g_map_travel.road);
    Store8(map + kMapTravelInputOffset, 1u);
    g_map_travel.armed_map = map;
    return true;
  }
  return false;
}

bool UseMapRoadFallback(uint32_t map, bool admitted) {
  std::lock_guard lock(g_travel_mutex);
  return admitted && Enabled() && map != 0u && map == g_overridden_map;
}

bool ShowCollectibles() { return Enabled() && REXCVAR_GET(cheat_show_collectibles); }

std::optional<CollectibleCount> CountCollectibles() {
  const PassPageCache pages;
  const uint32_t manager = ActivityManager();
  if (manager == 0u) return std::nullopt;
  const uint32_t begin = Load32(manager + kManagerBegin);
  const uint32_t end = Load32(manager + kManagerEnd);
  if (end < begin || (end - begin) % 4u != 0u || (end - begin) > 4u * 4096u ||
      !Readable(begin, end - begin)) {
    return std::nullopt;
  }
  CollectibleCount count;
  for (uint32_t slot = begin; slot < end; slot += 4u) {
    const uint32_t activity = LoadPointer(slot, kActivityRevealed + 1u);
    if (activity == 0u) continue;
    const auto item = Inspect(activity);
    if (!item) continue;
    (item->flyer ? count.discount_signs : count.barn_finds) += 1u;
    (item->flyer ? count.discount_signs_found : count.barn_finds_found) += item->found ? 1u : 0u;
  }
  if (count.discount_signs + count.barn_finds == 0u) return std::nullopt;
  count.free_roam = FreeRoam();
  return count;
}

void UpdateCollectibleMarkers() {
  static bool shown = false;
  static uint32_t steps = 0;
  const bool wanted = ShowCollectibles();
  const bool changed = wanted != shown;
  if (!wanted && !changed) return;
  if (!changed && ++steps < 30u) return;
  steps = 0;
  shown = wanted;
  SyncMarkers(wanted, changed);
}

}  // namespace lavender_shift::cheats

// ---- FH2 TU2 Map Travel mid-asm hooks ------------------------------------

// TU v2 0x829659D8 (in sub_82965978): r30 = map, r31 = title_enabled,
// r11 = title_admitted (set r11 = 1 to admit travel).
void LavenderMapTravelGate(PPCRegister& r11, PPCRegister& r30, PPCRegister& r31) {
  if (lavender_shift::cheats::AllowMapTravel(r30.u32, (r31.u32 & 0xFFu) != 0u,
                                             (r11.u32 & 0xFFu) != 0u)) {
    r11.u64 = 1;
  }
}

// TU v2 0x82971930 (in sub_82970860, at lbz r11, 426(r31)): r31 = map,
// r20 = hovered marker (FH2 DELTA vs FH1 r21: zero r20 when arming custom road).
void LavenderMapTravelInput(PPCRegister& r20, PPCRegister& r31) {
  if (lavender_shift::cheats::PrepareMapTravelInput(r31.u32)) r20.u64 = 0;
}

// TU v2 0x82971944 (in sub_82970860, after bl 0x82965978): r3 = admitted,
// r31 = map, r20 = hovered marker (zero r20 for road fallback).
void LavenderMapTravelMarker(PPCRegister& r3, PPCRegister& r20, PPCRegister& r31) {
  if (lavender_shift::cheats::UseMapRoadFallback(r31.u32, (r3.u32 & 0xFFu) != 0u)) r20.u64 = 0;
}
