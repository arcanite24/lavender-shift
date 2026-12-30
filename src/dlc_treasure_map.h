#pragma once

namespace lavender_shift::dlc {

// The Treasure Map add-on (lavender_dlc_treasure_map). Called once per
// simulation step on the title's simulation thread: while the setting is on,
// runs a check twice a second that invokes FH2 TU2's own Treasure Map reveal
// once free roam's collectibles are live and not all revealed yet.
void UpdateTreasureMap();

// Whether the world's game mode object exists: sub_82A34260 (collectibles
// live) reads it without a null check, and while the title loads or leaves
// free roam it is null. Resolves world via FH2 TU2's [sub_8248F578([0x83422224], 0)].
// True when a guest call is safe.
bool GameModeReady();

// Invalidates cached ownership state after a profile decrypt/load so the next
// check verifies the newly loaded profile against the activity manager.
void InvalidateTreasureMap();

// Scopes a thread-local readable-page cache across GameModeReady() and DLC
// pointer walks so repeated checks within one tick do not re-query the OS.
struct ScopedReadablePageCache {
  ScopedReadablePageCache();
  ~ScopedReadablePageCache();
  ScopedReadablePageCache(const ScopedReadablePageCache&) = delete;
  ScopedReadablePageCache& operator=(const ScopedReadablePageCache&) = delete;
};

}  // namespace lavender_shift::dlc
