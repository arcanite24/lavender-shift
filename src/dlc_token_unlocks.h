#pragma once

#include <cstddef>
#include <cstdint>

namespace lavender_shift::dlc {

// Token-store unlocks kept in the profile itself. Called with each decrypted
// secure file as it loads (TU2 0x82DEE0D4); edits only the ForzaProfile body,
// and only to grant: turning a setting off never takes an unlock away.
void GrantProfileUnlocks(uint8_t* body, size_t size);

// Called once per simulation step on the title's simulation thread: grants
// Fast Travel Anywhere into the live profile value tree (once per loaded
// profile in free roam).
void UpdateTokenUnlocks();

// Invalidates cached granted-profile state after a profile decrypt/load.
void InvalidateTokenUnlocks();

}  // namespace lavender_shift::dlc
