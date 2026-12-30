#include "achievements/achievement_progress.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <iterator>
#include <mutex>
#include <string>
#include <string_view>

#include <rex/cvar.h>
#include <rex/ppc/context.h>
#include <rex/ppc/func.h>
#include <rex/system/kernel_state.h>
#include <rex/system/thread_state.h>
#include <rex/system/xmemory.h>

#include "diagnostics.h"
#include "guest_memory.h"

REXCVAR_DEFINE_BOOL(lavender_achievement_sound, true, "Achievements",
                    "Play FH2's UI notification cue when an achievement unlocks")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_BOOL(lavender_achievement_milestones, true, "Achievements",
                    "Show milestone notifications as tracked or major achievements advance")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);

namespace lavender_shift::achievements {
namespace {

// Verified FH2 TU2 addresses (0.0.2.12).
constexpr uint32_t kWorldHolderGlobal = 0x83422224u;
constexpr uint32_t kGetWorldSlot = 0x8248F578u;
constexpr uint32_t kWorldSessionOffset = 124u;
constexpr uint32_t kSessionGameModeOffset = 56u;
constexpr uint32_t kGameModeFreeRoam = 17u;

constexpr uint32_t kGetWorldComponents = 0x827432B0u;
constexpr uint32_t kActivityMgrIndexGlobal = 0x834467ACu;
constexpr uint32_t kActivityVecBeginOffset = 36u;
constexpr uint32_t kActivityVecEndOffset = 40u;
constexpr uint32_t kFlyersVtable = 0x8209EBD4u;
constexpr uint32_t kFlyerSmashedOffset = 140u;
constexpr uint32_t kFlyerStateOffset = 148u;
constexpr uint32_t kFlyerStateSmashedOffset = 44u;
constexpr uint32_t kBarnFindVtable = 0x8209E93Cu;
// Verified TU2 CActivityBarnFind (sub_82A21498 / sub_82A3AF40 / sub_82A3B150):
// +9 is m_bActive (cleared back to 0 when restoration completes), +529 is collected,
// and +440 points to CBarnFindState (+44 discovered, +45 collected).
constexpr uint32_t kBarnFindActiveOffset = 9u;
constexpr uint32_t kBarnFindStateOffset = 440u;
constexpr uint32_t kBarnFindCollectedOffset = 529u;
constexpr uint32_t kBarnFindStateDiscoveredOffset = 44u;
constexpr uint32_t kBarnFindStateCollectedOffset = 45u;

// Verified FH2 TU2 CAudioEngine hook for achievement unlock sound.
constexpr uint32_t kAudioEngineUpdate = 0x82D3C080u;
constexpr uint32_t kAudioEngineGlobal = 0x83588ECCu;
constexpr uint32_t kAudioCreateEventSlot = 304u;
constexpr uint32_t kCueReleaseSlot = 12u;
constexpr uint32_t kCuePlaySlot = 72u;
constexpr uint32_t kCueStopSlot = 76u;
constexpr uint32_t kCueIsPlayingSlot = 84u;
constexpr uint32_t kCueGetNumChannelsSlot = 88u;
constexpr const char* kNotificationGroup = "UIInGame/Master/UI/Notification";
constexpr const char* kNotificationCue = "HZ2_SFX_HUD_Notification_GenericOn_01";

// Self-describing big-endian ForzaProfile value-tree section:
// [u32 count] followed by `count` entries:
//   [u32 name_len][name bytes][u32 0x20][u32 0][u8 type][value]
// Struct entries (type 0x0F) contain a nested [u32 count] and child entries.
constexpr uint32_t kMaxProfileFields = 4096u;
constexpr uint32_t kMaxProfileNameLen = 256u;
constexpr int kMaxProfileDepth = 8;

bool ReadBe32(const uint8_t* data, size_t size, size_t& cursor, uint32_t& out) {
  if (cursor + 4 > size) return false;
  out = (uint32_t(data[cursor]) << 24) | (uint32_t(data[cursor + 1]) << 16) |
        (uint32_t(data[cursor + 2]) << 8) | uint32_t(data[cursor + 3]);
  cursor += 4;
  return true;
}

bool SkipProfileValue(const uint8_t* data, size_t size, size_t& cursor, uint8_t type, int depth);

bool SearchProfileStruct(const uint8_t* data, size_t size, size_t& cursor, std::string_view target,
                         int depth, std::optional<uint32_t>& found) {
  if (depth > kMaxProfileDepth) return false;
  uint32_t count = 0;
  if (!ReadBe32(data, size, cursor, count) || count > kMaxProfileFields) return false;

  const size_t slash = target.find('/');
  const std::string_view head = slash == std::string_view::npos ? target : target.substr(0, slash);
  const std::string_view tail =
      slash == std::string_view::npos ? std::string_view{} : target.substr(slash + 1);

  for (uint32_t i = 0; i < count; ++i) {
    uint32_t name_len = 0;
    if (!ReadBe32(data, size, cursor, name_len) || name_len == 0 ||
        name_len > kMaxProfileNameLen || cursor + name_len > size) {
      return false;
    }
    const std::string_view name(reinterpret_cast<const char*>(data + cursor), name_len);
    cursor += name_len;

    uint32_t tag0 = 0, tag1 = 0;
    if (!ReadBe32(data, size, cursor, tag0) || !ReadBe32(data, size, cursor, tag1) ||
        tag0 != 0x20u || tag1 != 0u || cursor >= size) {
      return false;
    }
    const uint8_t type = data[cursor++];

    if (name == head) {
      if (tail.empty()) {
        if (type == 0x03u || type == 0x07u) {  // kUInt32 / kInt32
          uint32_t value = 0;
          if (!ReadBe32(data, size, cursor, value)) return false;
          found = value;
          return true;
        }
        if (type == 0x01u || type == 0x00u) {  // kUInt8 / kBool
          if (cursor >= size) return false;
          found = uint32_t(data[cursor++]);
          return true;
        }
        return false;
      }
      if (type == 0x0Fu) {  // kStruct
        return SearchProfileStruct(data, size, cursor, tail, depth + 1, found);
      }
      return false;
    }
    if (!SkipProfileValue(data, size, cursor, type, depth + 1)) return false;
  }
  return true;
}

bool SkipProfileValue(const uint8_t* data, size_t size, size_t& cursor, uint8_t type, int depth) {
  switch (type) {
    case 0x00u:  // kBool
    case 0x01u:  // kUInt8
      if (cursor + 1 > size) return false;
      cursor += 1;
      return true;
    case 0x02u:  // u16
      if (cursor + 2 > size) return false;
      cursor += 2;
      return true;
    case 0x03u:  // kUInt32
    case 0x07u:  // kInt32
    case 0x09u:  // kFloat
      if (cursor + 4 > size) return false;
      cursor += 4;
      return true;
    case 0x04u:  // kUInt64
    case 0x08u:  // i64
    case 0x0Au:  // double
      if (cursor + 8 > size) return false;
      cursor += 8;
      return true;
    case 0x0Fu: {  // kStruct
      if (depth > kMaxProfileDepth) return false;
      std::optional<uint32_t> unused;
      return SearchProfileStruct(data, size, cursor, std::string_view{}, depth, unused);
    }
    default:
      return false;
  }
}

std::optional<uint32_t> ReadProfileU32(const uint8_t* body, size_t size, std::string_view path) {
  if (!body || size < 4 || path.empty()) return std::nullopt;
  size_t cursor = 0;
  std::optional<uint32_t> found;
  if (!SearchProfileStruct(body, size, cursor, path, 0, found)) return std::nullopt;
  return found;
}

struct Snapshot {
  std::optional<uint32_t> driver_level;       // Main/Level
  std::optional<uint32_t> skill_points;       // Main/NumSkillTokens
  std::optional<uint32_t> reward_boards;      // live CActivityFlyers smashed
  std::optional<uint32_t> bounties;           // CompareStats/BountiesCollected
  std::optional<uint32_t> barn_finds;         // live CActivityBarnFind discovered
  std::optional<uint32_t> clean_racer;        // Main/NumFastCleanSkills
  bool free_roam = false;
};

std::mutex g_mutex;
Snapshot g_snapshot;
std::function<void(ProgressSource, uint32_t, uint32_t)> g_changed;
std::function<void(bool)> g_free_roam_changed;
CollectibleCounterFn g_collectible_counter;
std::atomic<bool> g_refresh{false};
std::atomic<bool> g_wanted{false};
uint32_t g_update_frames = 0;
uint32_t g_logged_boards = UINT32_MAX;
uint32_t g_logged_total_boards = UINT32_MAX;
uint32_t g_logged_barn_finds = UINT32_MAX;
uint32_t g_logged_total_barn_finds = UINT32_MAX;

std::optional<uint32_t> Value(const Snapshot& snapshot, ProgressSource source) {
  switch (source) {
    case ProgressSource::kDriverLevel:
      return snapshot.driver_level;
    case ProgressSource::kSkillPoints:
      return snapshot.skill_points;
    case ProgressSource::kRewardBoards:
      return snapshot.reward_boards;
    case ProgressSource::kBounties:
      return snapshot.bounties;
    case ProgressSource::kBarnFinds:
      return snapshot.barn_finds;
    case ProgressSource::kCleanRacerSkills:
      return snapshot.clean_racer;
    case ProgressSource::kNone:
      break;
  }
  return std::nullopt;
}

const char* SourceDiagnosticName(ProgressSource source) {
  switch (source) {
    case ProgressSource::kDriverLevel: return "driver_level";
    case ProgressSource::kSkillPoints: return "skill_points";
    case ProgressSource::kRewardBoards: return "reward_boards";
    case ProgressSource::kBounties: return "bounties";
    case ProgressSource::kBarnFinds: return "barn_finds";
    case ProgressSource::kCleanRacerSkills: return "clean_racer_skills";
    case ProgressSource::kNone: break;
  }
  return "none";
}

template <typename UpdateFn>
void Change(UpdateFn&& update) {
  constexpr ProgressSource kSources[] = {
      ProgressSource::kDriverLevel,  ProgressSource::kSkillPoints,
      ProgressSource::kRewardBoards, ProgressSource::kBounties,
      ProgressSource::kBarnFinds,    ProgressSource::kCleanRacerSkills,
  };
  struct Moved {
    ProgressSource source;
    uint32_t previous;
    uint32_t current;
  };
  Moved moved[std::size(kSources)];
  size_t count = 0;
  std::function<void(ProgressSource, uint32_t, uint32_t)> changed;
  {
    std::lock_guard lock(g_mutex);
    const Snapshot before = g_snapshot;
    update(g_snapshot);
    for (ProgressSource source : kSources) {
      const auto previous = Value(before, source);
      const auto current = Value(g_snapshot, source);
      if (current && current != previous) {
        moved[count++] = {source, previous.value_or(0), *current};
      }
    }
    changed = g_changed;
  }
  for (size_t i = 0; i < count; ++i) {
    diagnostics::RecordEvent("achievements.progress",
                             {{"source", SourceDiagnosticName(moved[i].source)},
                              {"previous", std::to_string(moved[i].previous)},
                              {"value", std::to_string(moved[i].current)}});
    if (changed) changed(moved[i].source, moved[i].previous, moved[i].current);
  }
}

uint32_t CallGuest(uint32_t address, std::initializer_list<uint32_t> args) {
  auto* kernel = rex::system::kernel_state();
  auto* thread = rex::runtime::ThreadState::Get();
  if (!kernel || !thread) return 0;
  auto* dispatcher = kernel->function_dispatcher();
  if (!dispatcher || !dispatcher->GetFunction(address)) return 0;
  std::array<uint64_t, 6> values{};
  std::copy(args.begin(), args.end(), values.begin());
  return uint32_t(dispatcher->ExecuteTrap(thread, address, values.data(), args.size()));
}

// Read-only FH2 TU2 free-roam collectible census (guest main thread only).
std::optional<CollectibleCensus> CountCollectiblesDefault() {
  using namespace lavender_shift::guest;
  auto* kernel = rex::system::kernel_state();
  if (!kernel || !kernel->memory() || !rex::runtime::ThreadState::Get()) return std::nullopt;

  CollectibleCensus census;
  if (Readable(kWorldHolderGlobal, 4)) {
    const uint32_t holder = LoadU32(kWorldHolderGlobal);
    if (holder) {
      const uint32_t slot = CallGuest(kGetWorldSlot, {holder, 0});
      const uint32_t world = slot && Readable(slot, 4) ? LoadU32(slot) : 0;
      const uint32_t session =
          world && Readable(world + kWorldSessionOffset, 4)
              ? LoadU32(world + kWorldSessionOffset)
              : 0;
      if (session && Readable(session + kSessionGameModeOffset, 4)) {
        census.free_roam = LoadU32(session + kSessionGameModeOffset) == kGameModeFreeRoam;
      }
    }
  }

  // sub_827432B0 returns CGameComponentRegistry*; slot array pointer is at [components + 0]
  // (verified in sub_82857B88 / sub_825C2C10: lwz r10, 0(r3); lwzx r3, r11, r10).
  const uint32_t components = CallGuest(kGetWorldComponents, {});
  if (!components || !Readable(components, 4) || !Readable(kActivityMgrIndexGlobal, 4)) {
    return std::nullopt;
  }
  const uint32_t array = LoadU32(components);
  const uint32_t mgr_index = LoadU32(kActivityMgrIndexGlobal);
  if (!array || mgr_index >= 512u || !Readable(array + mgr_index * 4u, 4)) return std::nullopt;
  const uint32_t manager = LoadU32(array + mgr_index * 4u);
  if (!manager || !Readable(manager + kActivityVecBeginOffset, 8)) return std::nullopt;

  const uint32_t begin = LoadU32(manager + kActivityVecBeginOffset);
  const uint32_t end = LoadU32(manager + kActivityVecEndOffset);
  if (!begin || end < begin || ((end - begin) & 3u) != 0u) return std::nullopt;
  const uint32_t count = (end - begin) / 4u;
  if (count == 0u || count > 4096u || !Readable(begin, end - begin)) return std::nullopt;

  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t activity = LoadU32(begin + i * 4u);
    if (!activity || !Readable(activity, 4)) continue;
    const uint32_t vtable = LoadU32(activity);
    if (vtable == kFlyersVtable && Readable(activity + kFlyerSmashedOffset, 1)) {
      ++census.reward_boards;
      bool smashed = LoadU8(activity + kFlyerSmashedOffset) != 0u;
      if (!smashed && Readable(activity + kFlyerStateOffset, 4)) {
        const uint32_t state = LoadU32(activity + kFlyerStateOffset);
        if (state && Readable(state + kFlyerStateSmashedOffset, 1)) {
          smashed = LoadU8(state + kFlyerStateSmashedOffset) != 0u;
        }
      }
      if (smashed) ++census.reward_boards_found;
    } else if (vtable == kBarnFindVtable && Readable(activity + kBarnFindCollectedOffset, 1)) {
      ++census.barn_finds;
      bool found = LoadU8(activity + kBarnFindActiveOffset) != 0u ||
                   LoadU8(activity + kBarnFindCollectedOffset) != 0u;
      if (!found && Readable(activity + kBarnFindStateOffset, 4)) {
        const uint32_t state = LoadU32(activity + kBarnFindStateOffset);
        if (state && Readable(state + kBarnFindStateCollectedOffset, 1)) {
          found = LoadU8(state + kBarnFindStateDiscoveredOffset) != 0u ||
                  LoadU8(state + kBarnFindStateCollectedOffset) != 0u;
        }
      }
      if (found) ++census.barn_finds_found;
    }
  }
  return census;
}

// FH2 TU2 CAudioEngine::Update hook: plays the UI notification cue safely on
// the guest audio thread when an achievement unlocks.
PPCFunc* g_ui_audio_update = nullptr;
std::atomic<uint32_t> g_ui_sounds_requested{0};

void UpdateUiSounds(PPCContext& ctx, uint8_t* base) {
  using namespace lavender_shift::guest;
  static uint32_t consumed = 0;
  static uint32_t cue = 0;
  static uint32_t scratch = 0;

  auto method = [](uint32_t object, uint32_t offset) -> uint32_t {
    if (!object || !Readable(object, 4)) return 0;
    const uint32_t table = LoadU32(object);
    if (!table || !Readable(table + offset, 4)) return 0;
    const uint32_t value = LoadU32(table + offset);
    return value && Readable(value, 4) ? value : 0;
  };
  auto release = [&] {
    if (const uint32_t stop = method(cue, kCueStopSlot)) CallGuest(stop, {cue});
    if (const uint32_t rel = method(cue, kCueReleaseSlot)) CallGuest(rel, {cue});
    cue = 0;
  };

  if (cue) {
    const uint32_t playing = method(cue, kCueIsPlayingSlot);
    const uint32_t channels = method(cue, kCueGetNumChannelsSlot);
    if (!playing || !channels || (!CallGuest(playing, {cue}) && !CallGuest(channels, {cue}))) {
      release();
    }
  }

  const uint32_t requested = g_ui_sounds_requested.load(std::memory_order_acquire);
  if (requested != consumed) {
    consumed = requested;
    const uint32_t engine = Readable(kAudioEngineGlobal, 4) ? LoadU32(kAudioEngineGlobal) : 0;
    const uint32_t create = method(engine, kAudioCreateEventSlot);
    auto* kernel = rex::system::kernel_state();
    auto* memory = kernel ? kernel->memory() : nullptr;
    if (memory && !scratch) scratch = memory->SystemHeapAlloc(128, 16);
    if (create && scratch && memory) {
      if (cue) release();  // One notification sound at a time.
      auto* text = reinterpret_cast<char*>(memory->virtual_membase() + scratch);
      std::snprintf(text + 16, 48, "%s", kNotificationGroup);
      std::snprintf(text + 64, 64, "%s", kNotificationCue);
      StoreU32(scratch, 0);
      CallGuest(create, {scratch, engine, scratch + 16u, scratch + 64u, 1u});
      cue = LoadU32(scratch);
      const uint32_t play = method(cue, kCuePlaySlot);
      if (play) CallGuest(play, {cue, 0u});
      diagnostics::RecordEvent("achievements.sound",
                               {{"result", !cue ? "no_cue" : play ? "played" : "no_play"}});
      if (cue && !play) release();
    }
  }

  if (g_ui_audio_update) g_ui_audio_update(ctx, base);
}

}  // namespace

void ObserveProfile(const uint8_t* body, size_t size) {
  // Only career profile bodies carry these keys; option-only bodies leave the
  // snapshot alone.
  const auto level = ReadProfileU32(body, size, "Main/Level");
  const auto skill_tokens = ReadProfileU32(body, size, "Main/NumSkillTokens");
  const auto clean_skills = ReadProfileU32(body, size, "Main/NumFastCleanSkills");
  const auto bounties = ReadProfileU32(body, size, "CompareStats/BountiesCollected");
  if (!level && !skill_tokens && !clean_skills && !bounties) return;

  diagnostics::RecordEvent(
      "achievements.profile",
      {{"driver_level", level ? std::to_string(*level) : ""},
       {"skill_tokens", skill_tokens ? std::to_string(*skill_tokens) : ""},
       {"clean_racer_skills", clean_skills ? std::to_string(*clean_skills) : ""},
       {"bounties_collected", bounties ? std::to_string(*bounties) : ""}});
  Change([&](Snapshot& snapshot) {
    if (level) snapshot.driver_level = *level;
    if (skill_tokens) snapshot.skill_points = *skill_tokens;
    if (clean_skills) snapshot.clean_racer = *clean_skills;
    if (bounties) snapshot.bounties = *bounties;
  });
}

void ObserveCollectibles(const CollectibleCensus& census) {
  if (census.reward_boards_found != g_logged_boards ||
      census.reward_boards != g_logged_total_boards ||
      census.barn_finds_found != g_logged_barn_finds ||
      census.barn_finds != g_logged_total_barn_finds) {
    g_logged_boards = census.reward_boards_found;
    g_logged_total_boards = census.reward_boards;
    g_logged_barn_finds = census.barn_finds_found;
    g_logged_total_barn_finds = census.barn_finds;
    diagnostics::RecordEvent("achievements.census",
                             {{"reward_boards", std::to_string(census.reward_boards)},
                              {"reward_boards_found", std::to_string(census.reward_boards_found)},
                              {"barn_finds", std::to_string(census.barn_finds)},
                              {"barn_finds_found", std::to_string(census.barn_finds_found)},
                              {"free_roam", census.free_roam ? "1" : "0"}});
  }
  bool was_free_roam = false;
  Change([&](Snapshot& snapshot) {
    was_free_roam = snapshot.free_roam;
    snapshot.free_roam = census.free_roam;
    if (census.reward_boards > 0) snapshot.reward_boards = census.reward_boards_found;
    if (census.barn_finds > 0) snapshot.barn_finds = census.barn_finds_found;
  });
  if (census.free_roam != was_free_roam) {
    std::function<void(bool)> callback;
    {
      std::lock_guard lock(g_mutex);
      callback = g_free_roam_changed;
    }
    if (callback) callback(census.free_roam);
  }
}

void SetCollectibleCounter(CollectibleCounterFn counter) {
  std::lock_guard lock(g_mutex);
  g_collectible_counter = std::move(counter);
}

void Update() {
  // Every two seconds at 60 Hz while wanted, or at once after RequestRefresh().
  const bool requested = g_refresh.exchange(false, std::memory_order_acq_rel);
  if (!requested && (!g_wanted.load(std::memory_order_relaxed) || ++g_update_frames < 120u)) {
    return;
  }
  g_update_frames = 0;

  CollectibleCounterFn counter;
  {
    std::lock_guard lock(g_mutex);
    counter = g_collectible_counter;
  }
  const auto census = counter ? counter() : CountCollectiblesDefault();
  if (census) {
    ObserveCollectibles(*census);
  } else {
    bool was_free_roam = false;
    std::function<void(bool)> callback;
    {
      std::lock_guard lock(g_mutex);
      was_free_roam = g_snapshot.free_roam;
      g_snapshot.free_roam = false;
      callback = g_free_roam_changed;
    }
    if (was_free_roam && callback) callback(false);
  }
}

void RequestRefresh() { g_refresh.store(true, std::memory_order_release); }

void SetWanted(bool wanted) { g_wanted.store(wanted, std::memory_order_relaxed); }

std::optional<Progress> ProgressFor(uint32_t id) {
  const auto meta = FindAchievementMeta(id);
  if (!meta || meta->progress == ProgressSource::kNone || meta->target == 0) return std::nullopt;
  std::lock_guard lock(g_mutex);
  const auto value = Value(g_snapshot, meta->progress);
  if (!value) return std::nullopt;
  return Progress{*value, meta->target};
}

bool InFreeRoam() {
  std::lock_guard lock(g_mutex);
  return g_snapshot.free_roam;
}

void SetChangedCallback(
    std::function<void(ProgressSource source, uint32_t previous, uint32_t current)> callback) {
  std::lock_guard lock(g_mutex);
  g_changed = std::move(callback);
}

void SetFreeRoamCallback(std::function<void(bool free_roam)> callback) {
  std::lock_guard lock(g_mutex);
  g_free_roam_changed = std::move(callback);
}

void PlayNotificationSound() {
  auto* kernel = rex::system::kernel_state();
  auto* dispatcher = kernel ? kernel->function_dispatcher() : nullptr;
  if (!dispatcher) return;
  static std::once_flag installed;
  std::call_once(installed, [dispatcher] {
    g_ui_audio_update = dispatcher->GetFunction(kAudioEngineUpdate);
    const bool ok =
        g_ui_audio_update && dispatcher->SetFunction(kAudioEngineUpdate, UpdateUiSounds);
    if (!ok) g_ui_audio_update = nullptr;
    diagnostics::RecordEvent("achievements.sound_hook", {{"installed", ok ? "1" : "0"}});
  });
  if (g_ui_audio_update) g_ui_sounds_requested.fetch_add(1, std::memory_order_release);
}

bool SoundEnabled() { return REXCVAR_GET(lavender_achievement_sound); }

bool MilestonesEnabled() { return REXCVAR_GET(lavender_achievement_milestones); }

void ResetForTest() {
  std::lock_guard lock(g_mutex);
  g_snapshot = Snapshot{};
  g_changed = nullptr;
  g_free_roam_changed = nullptr;
  g_collectible_counter = nullptr;
  g_refresh.store(false, std::memory_order_relaxed);
  g_wanted.store(false, std::memory_order_relaxed);
  g_update_frames = 0;
  g_logged_boards = UINT32_MAX;
  g_logged_total_boards = UINT32_MAX;
  g_logged_barn_finds = UINT32_MAX;
  g_logged_total_barn_finds = UINT32_MAX;
}

}  // namespace lavender_shift::achievements
