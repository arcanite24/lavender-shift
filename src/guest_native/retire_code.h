#pragma once

namespace rex::memory {
class Memory;
}

namespace lavender_shift::guest_native {

// lavender_retire_guest_code (NN-6.7): checks every replacement's guest
// code, then takes access from (and with mode 2 frees) the translated code
// bytes outside jump-table pages.
void RetireGuestCode(rex::memory::Memory* memory);

}  // namespace lavender_shift::guest_native
