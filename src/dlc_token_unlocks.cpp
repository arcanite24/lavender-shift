#include "dlc_token_unlocks.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <initializer_list>

#include <fmt/format.h>

#include <rex/cvar.h>
#include <rex/memory.h>
#include <rex/system/function_dispatcher.h>
#include <rex/system/kernel_state.h>
#include <rex/system/thread_state.h>
#include <rex/system/xmemory.h>

#include "diagnostics.h"
#include "dlc_treasure_map.h"
#include "save/profile_body.h"

// On by default, like the Treasure Map: the purchase can no longer be made.
REXCVAR_DEFINE_BOOL(lavender_dlc_fast_travel_anywhere, true, "Lavender Shift",
                    "Own the Fast Travel Anywhere unlock: fast travel from the map to any road, "
                    "as buying it did. Saved with the profile; turning it off later does not take "
                    "it away")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);

// FH2 TU2 Fast Travel Anywhere profile value tree store (verified in
// sub_82729B88 & sub_82857CD4 purchase completion):
//   profile = sub_829D1F70([0x8344DA70])
//   value   = sub_82D8E830(&value, 1)              (CProfileValue bool, type 0)
//   tree    = profile->vtable[+88](profile)
//   sub_82551830(tree, 0x8201C518 /*"Main/FastTravelAnywhere"*/, &value)
//   sub_82D8E010(&value)                           (destroys value)
namespace {

constexpr uint32_t kProfileHolder = 0x8344DA70u;
constexpr uint32_t kGetProfile = 0x829D1F70u;
constexpr uint32_t kMakeBool = 0x82D8E830u;
constexpr uint32_t kSetPath = 0x82551830u;
constexpr uint32_t kDestroyValue = 0x82D8E010u;
constexpr uint32_t kTreeMethod = 88u;
constexpr uint32_t kPathString = 0x8201C518u;  // "Main/FastTravelAnywhere"
constexpr uint32_t kValueBytes = 64u;

std::atomic<bool> g_invalidate_profile{false};
uint32_t g_granted_profile = 0;

uint32_t Load32(uint32_t address) {
  auto* base = rex::system::kernel_state()->memory()->virtual_membase();
  return static_cast<uint32_t>(*rex::memory::GuestPtr<rex::be_u32*>(base, address));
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
    if (!rex::memory::IsHostReadable(host)) {
      return false;
    }
    const size_t page_left = page_size - (reinterpret_cast<uintptr_t>(host) % page_size);
    cursor += std::min<uint64_t>(uint64_t(end) - cursor + 1u, page_left);
  }
  return true;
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

// Runs on the simulation thread, once per loaded profile, in free roam.
void GrantFastTravelAnywhere() {
  if (g_invalidate_profile.exchange(false, std::memory_order_acq_rel)) {
    g_granted_profile = 0;
  }
  const lavender_shift::dlc::ScopedReadablePageCache cache;
  if (!lavender_shift::dlc::GameModeReady() || !Readable(kProfileHolder, 4u)) return;
  const uint32_t holder = Load32(kProfileHolder);
  if (!holder) return;
  const uint32_t profile = CallGuest(kGetProfile, {holder});
  if (!profile || profile == g_granted_profile || !Readable(profile, 4u)) return;
  const uint32_t vtable = Load32(profile);
  if (!Readable(vtable + kTreeMethod, 4u)) return;
  const uint32_t tree = CallGuest(Load32(vtable + kTreeMethod), {profile});
  if (!tree) return;
  auto* memory = rex::system::kernel_state()->memory();
  const uint32_t value = memory->SystemHeapAlloc(kValueBytes, 16u);
  if (!value) return;
  std::memset(memory->TranslateVirtual(value), 0, kValueBytes);
  CallGuest(kMakeBool, {value, 1u});
  CallGuest(kSetPath, {tree, kPathString, value});
  CallGuest(kDestroyValue, {value});
  memory->SystemHeapFree(value);
  g_granted_profile = profile;
  lavender_shift::diagnostics::RecordEvent(
      "dlc.fast_travel_anywhere",
      {{"action", "granted"}, {"profile", fmt::format("{:08X}", profile)}});
}

}  // namespace

namespace lavender_shift::dlc {

void InvalidateTokenUnlocks() {
  g_invalidate_profile.store(true, std::memory_order_release);
}

void UpdateTokenUnlocks() {
  static uint32_t steps = 0;
  if (!REXCVAR_GET(lavender_dlc_fast_travel_anywhere)) return;
  if (++steps < 60u) return;
  steps = 0;
  GrantFastTravelAnywhere();
}

void GrantProfileUnlocks(uint8_t* body, size_t size) {
  if (!body || !REXCVAR_GET(lavender_dlc_fast_travel_anywhere)) return;
  // Other secure files pass through here too; only the profile has Main.
  if (!save::FindProfileField(body, size, "Main/Credits")) return;
  const auto field = save::FindProfileField(body, size, "Main/FastTravelAnywhere");
  if (!field || field->type != save::FieldType::kBool || field->size == 0 ||
      field->offset + field->size > size) {
    return;
  }
  uint8_t* value = body + field->offset;
  if (value[field->size - 1]) return;
  std::memset(value, 0, field->size);
  value[field->size - 1] = 1;
  diagnostics::RecordEvent("dlc.fast_travel_anywhere", {{"action", "granted_at_load"}});
}

}  // namespace lavender_shift::dlc
