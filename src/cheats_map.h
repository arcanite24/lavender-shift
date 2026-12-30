#pragma once

#include <cstdint>
#include <optional>

namespace lavender_shift::cheats {

// Map markers for hidden collectibles: whether the map should show every
// reward board and spawned barn find (cheat_show_collectibles, with cheats on).
bool ShowCollectibles();

// Called once per simulation step on the simulation thread: while the cheat is
// on, runs a pass twice a second that puts unfound collectibles' markers on
// the title's map and minimap, and removes them when turned off.
void UpdateCollectibleMarkers();

// A read-only count of free-roam collectibles (reward boards and barn finds);
// nullopt while the world's activities are not loaded. Reads guest memory only
// and works with cheats off. Simulation thread only.
struct CollectibleCount {
  uint32_t discount_signs = 0, discount_signs_found = 0;
  uint32_t barn_finds = 0, barn_finds_found = 0;
  bool free_roam = false;
};
std::optional<CollectibleCount> CountCollectibles();

}  // namespace lavender_shift::cheats
