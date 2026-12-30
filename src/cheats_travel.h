#pragma once

#include <cstdint>
#include <optional>

#include "cheats_destination.h"

namespace lavender_shift::cheats {

// UI snapshots contain coordinates only; guest objects stay on the simulation thread.
std::optional<Destination> MapDestination();
// True means queued. The title may reject it; teleport waits for its map and
// expires after ten seconds. Neither return value certifies a landing.
bool RequestGpsDestination(const Destination& point);
bool RequestTeleportDestination(const Destination& point);
// Called once per simulation step on the simulation thread.
void UpdateDestinations();
void GpsDestinationApplied();
void TeleportDestinationApplied();

// Native map hooks (FH2 TU2 MapTravelGate 0x829659D8, MapTravelInput 0x82971930,
// MapTravelMarker 0x82971944). None replaces the title's travel or streaming sequence.
// title_admitted is the predicate's own result before the trainer override.
bool AllowMapTravel(uint32_t map, bool title_enabled, bool title_admitted);
// True when a queued request was armed; the map then clears its hovered marker (r20).
bool PrepareMapTravelInput(uint32_t map);
// After the map update's predicate call: true when FAST TRAVEL ANYWHERE alone
// admitted the travel, so the hovered marker (r20, one the title refused) is
// dropped for the nearest road point.
bool UseMapRoadFallback(uint32_t map, bool admitted);

}  // namespace lavender_shift::cheats
