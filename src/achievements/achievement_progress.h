#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>

#include "achievements/fh2_achievements.h"

namespace lavender_shift::achievements {

// Progress toward locked FH2 achievements, from read-only snapshots taken at
// safe points: the decrypted ForzaProfile body at each load and save, and a
// read-only pass over free-roam collectibles on the title's main thread.
// Nothing here writes guest gameplay state. Thread safe.

struct Progress {
  uint32_t current = 0;
  uint32_t target = 0;

  float fraction() const {
    return target ? float(current < target ? current : target) / float(target) : 0.0f;
  }
};

struct CollectibleCensus {
  uint32_t reward_boards = 0;
  uint32_t reward_boards_found = 0;
  uint32_t barn_finds = 0;
  uint32_t barn_finds_found = 0;
  bool free_roam = false;
};

using CollectibleCounterFn = std::function<std::optional<CollectibleCensus>()>;

// Plaintext ForzaProfile body from save.after_decrypt / save.before_encrypt.
void ObserveProfile(const uint8_t* body, size_t size);

// Direct collectible census observation (from guest main thread or unit tests).
void ObserveCollectibles(const CollectibleCensus& census);

// Optional external collectible counter (e.g., cheats::CountCollectibles or a
// test double). When unset, Update() runs a read-only TU2 guest census if a
// runtime is active.
void SetCollectibleCounter(CollectibleCounterFn counter);

// Once per title frame on the title's main guest thread (LavenderObserveSimulationDelta):
// refreshes the collectible count every ~2 s while wanted or after RequestRefresh().
void Update();

// Requests a fresh collectible count on the next title frame.
void RequestRefresh();

// The progress of achievement `id`, or nullopt when it has no source or the
// source has not been observed yet.
std::optional<Progress> ProgressFor(uint32_t id);

// Whether the player is in free roam as of the latest census.
bool InFreeRoam();

// Called when a source's value changes (may fire on a guest thread; UI posts
// to its own thread).
void SetChangedCallback(
    std::function<void(ProgressSource source, uint32_t previous, uint32_t current)> callback);

// Called when free-roam state transitions; the tracked chip shows only there.
void SetFreeRoamCallback(std::function<void(bool free_roam)> callback);

// Keeps periodic counting active (e.g., while an achievement is tracked).
void SetWanted(bool wanted);

// Plays FH2's UI notification cue ("UIInGame/Master/UI/Notification" /
// "HZ2_SFX_HUD_Notification_GenericOn_01") on the guest audio thread by
// chaining CAudioEngine::Update (TU2 0x82D3C080). Safe to call from any thread.
void PlayNotificationSound();

// Whether achievement unlock sound / milestone toast cvars are enabled.
bool SoundEnabled();
bool MilestonesEnabled();

// Clears cached snapshot, callbacks, and counters (for unit tests).
void ResetForTest();

}  // namespace lavender_shift::achievements
