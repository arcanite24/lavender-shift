#include "dlc_treasure_map.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <initializer_list>
#include <utility>

#include <fmt/format.h>

#include <rex/cvar.h>
#include <rex/memory.h>
#include <rex/system/function_dispatcher.h>
#include <rex/system/kernel_state.h>
#include <rex/system/thread_state.h>
#include <rex/system/xmemory.h>

#include "diagnostics.h"

// On by default, since Xbox 360 token purchases can no longer be made.
REXCVAR_DEFINE_BOOL(lavender_dlc_treasure_map, true, "Lavender Shift",
                    "Own the Treasure Map add-on: every reward board, and each barn find's "
                    "exact location once its rumour starts, show on the map, as buying it did. "
                    "Applied in free roam and saved with the profile; turning it off later does "
                    "not hide them again")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);

// FH2 TU2 Treasure Map (verified from default_tu2_ghidra.pe & TU2 PPC):
// - World: slot = sub_8248F578([0x83422224], 0); world = [slot] (NEVER FH1 [[[holder]+4]+4]).
// - Components: sub_827432B0() == [[[0x83422224] + 4] + 116]; activity manager
//   slot index at 0x834467AC (components.activity_mgr_idx).
// - CActivityComponent activities std::vector<CActivity*> is at manager + 36
//   (begin) / manager + 40 (end) (shifted +32 vs FH1 +4/+8).
// - CActivity + 8 = u8 revealed, vt[+76] = Reveal(), vt[+84] = HasSavedRecord().
// - sub_82A34260(act): collectibles live in free roam.
// - sub_82A2AB60(mgr): 1 when every revealable activity with a saved record is revealed.
// - sub_82A2AAA8(mgr): reveals all activities and persists into the profile.
namespace {

constexpr uint32_t kGameHolder = 0x83422224u;
constexpr uint32_t kWorldOf = 0x8248F578u;
constexpr uint32_t kHolderHandle = 4u;
constexpr uint32_t kHandleComponents = 116u;
constexpr uint32_t kActivityManagerIndex = 0x834467ACu;
constexpr uint32_t kManagerBegin = 36u;
constexpr uint32_t kManagerEnd = 40u;
constexpr uint32_t kActivityRevealed = 8u;  // u8, set by Reveal() (vt[+76])

constexpr uint32_t kCollectiblesLive = 0x82A34260u;
constexpr uint32_t kAllRevealed = 0x82A2AB60u;
constexpr uint32_t kRevealAll = 0x82A2AAA8u;

constexpr size_t kReadablePageSlots = 256;
constexpr size_t kReadablePageProbeLimit = 8;
thread_local uint32_t g_readable_cache_depth = 0;
thread_local std::array<uintptr_t, kReadablePageSlots> g_readable_pages{};
std::atomic<bool> g_invalidate_owned{false};

bool HostPageReadable(const void* host, size_t page_size) {
  if (g_readable_cache_depth == 0) return rex::memory::IsHostReadable(host);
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

uint32_t LoadPointer(uint32_t address, uint32_t size) {
  if (!Readable(address, 4)) return 0;
  const uint32_t value = Load32(address);
  return Readable(value, size) ? value : 0;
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

uint32_t ActivityManager() {
  const uint32_t holder = LoadPointer(kGameHolder, kHolderHandle + 4u);
  const uint32_t handle = holder ? LoadPointer(holder + kHolderHandle, kHandleComponents + 4u) : 0u;
  const uint32_t components = handle ? LoadPointer(handle + kHandleComponents, 4u) : 0u;
  const uint32_t array = components ? LoadPointer(components, 4u) : 0u;
  if (!array || !Readable(kActivityManagerIndex, 4u)) return 0u;
  const uint32_t index = Load32(kActivityManagerIndex);
  if (index > 4096u) return 0u;
  return LoadPointer(array + 4u * index, kManagerEnd + 4u);
}

std::pair<uint32_t, uint32_t> CountRevealed(uint32_t manager) {
  const uint32_t begin = Load32(manager + kManagerBegin);
  const uint32_t end = Load32(manager + kManagerEnd);
  if (end < begin || (end - begin) % 4u != 0u || (end - begin) > 4u * 4096u ||
      !Readable(begin, end - begin)) {
    return {0u, 0u};
  }
  uint32_t revealed = 0;
  for (uint32_t slot = begin; slot < end; slot += 4u) {
    const uint32_t activity = LoadPointer(slot, kActivityRevealed + 1u);
    revealed += activity && Load8(activity + kActivityRevealed) != 0 ? 1u : 0u;
  }
  return {(end - begin) / 4u, revealed};
}

bool HasActivities(uint32_t manager) {
  const uint32_t begin = Load32(manager + kManagerBegin);
  const uint32_t end = Load32(manager + kManagerEnd);
  return end > begin && (end - begin) % 4u == 0u && (end - begin) <= 4u * 4096u &&
         Readable(begin, 4u);
}

// Runs on the simulation thread: reveals everything once when free roam's
// collectibles are live and something is still hidden.
void ApplyTreasureMap() {
  static uint32_t logged_owned = 0;
  static uint32_t owned_checks = 0;
  if (g_invalidate_owned.exchange(false, std::memory_order_acq_rel)) {
    logged_owned = 0;
    owned_checks = 0;
  }
  const uint32_t manager = ActivityManager();
  if (manager == 0u || !lavender_shift::dlc::GameModeReady()) return;
  const bool same_owned = (manager == logged_owned);
  if (same_owned && ++owned_checks % 20u != 0u) return;
  if ((CallGuest(kCollectiblesLive, {0u}) & 0xFFu) == 0u) return;
  if (same_owned) {
    if (!HasActivities(manager)) return;
    if ((CallGuest(kAllRevealed, {manager}) & 0xFFu) != 0u) return;
  }
  const auto [activities, before] = CountRevealed(manager);
  if (activities == 0u) return;
  if ((CallGuest(kAllRevealed, {manager}) & 0xFFu) != 0u) {
    if (logged_owned != manager) {
      logged_owned = manager;
      lavender_shift::diagnostics::RecordEvent(
          "dlc.treasure_map", {{"action", "owned"},
                               {"activities", fmt::format("{}", activities)},
                               {"revealed", fmt::format("{}", before)}});
    }
    return;
  }
  CallGuest(kRevealAll, {manager});
  const uint32_t after = CountRevealed(manager).second;
  const bool owned = (CallGuest(kAllRevealed, {manager}) & 0xFFu) != 0u;
  logged_owned = owned ? manager : 0u;
  lavender_shift::diagnostics::RecordEvent(
      "dlc.treasure_map", {{"action", "revealed"},
                           {"activities", fmt::format("{}", activities)},
                           {"revealed_before", fmt::format("{}", before)},
                           {"revealed_after", fmt::format("{}", after)},
                           {"owned", owned ? "1" : "0"}});
}

}  // namespace

namespace lavender_shift::dlc {

ScopedReadablePageCache::ScopedReadablePageCache() {
  if (g_readable_cache_depth++ == 0) g_readable_pages.fill(0);
}

ScopedReadablePageCache::~ScopedReadablePageCache() {
  if (--g_readable_cache_depth == 0) g_readable_pages.fill(0);
}

void InvalidateTreasureMap() {
  g_invalidate_owned.store(true, std::memory_order_release);
}

bool GameModeReady() {
  // FH2 TU2 world path: slot = sub_8248F578([0x83422224], 0); world = [slot];
  // session = [world + 124]; game_mode at [session + 56].
  constexpr uint32_t kWorldSession = 124u;
  constexpr uint32_t kSessionGameMode = 56u;
  const ScopedReadablePageCache cache;
  const uint32_t holder = LoadPointer(kGameHolder, 8u);
  if (!holder) return false;
  const uint32_t slot = CallGuest(kWorldOf, {holder, 0u});
  const uint32_t world = slot ? LoadPointer(slot, kWorldSession + 4u) : 0u;
  return world != 0u && LoadPointer(world + kWorldSession, kSessionGameMode + 4u) != 0u;
}

void UpdateTreasureMap() {
  static uint32_t steps = 0;
  if (!REXCVAR_GET(lavender_dlc_treasure_map)) return;
  if (++steps < 30u) return;
  steps = 0;
  const ScopedReadablePageCache cache;
  ApplyTreasureMap();
}

}  // namespace lavender_shift::dlc
