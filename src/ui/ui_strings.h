#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace lavender_shift::ui {

// Replacement text for entries of FH2's string tables (.str LSB2 chunks),
// keyed by the table's file name ("an_pausemenu.str", any case) and the
// entry's 16-bit key hash. A replacement applies when the title next loads
// the table and may be longer than the stock text: the loader's buffer gets
// room for it (StringTableSlack at TU2 0x82E35E14) and the entry is pointed
// at a copy appended to the string pool (at TU2 0x82E35E5C).
// With `replace` false an existing replacement is kept (the host's defaults
// yield to mods').
void SetUiString(std::string_view table, uint16_t key, std::u16string text, bool replace = true);

// Clears all registered overrides for `table` (primarily for unit tests).
void ClearUiStrings(std::string_view table);

struct UiStringOverride {
  uint16_t key = 0;
  std::u16string text;
};

// The replacements for the table loaded from `path` (a VFS path ending in the
// table's name), in key order.
std::vector<UiStringOverride> UiStringsFor(std::string_view path);

// Extra bytes the loader must allocate for `path`'s string chunk so every
// replacement fits after the stock pool.
uint32_t StringTableSlack(std::string_view path);

// UTF-8 to UTF-16; invalid sequences become U+FFFD.
std::u16string Utf8ToUtf16(std::string_view text);

// Applies registered overrides for `path` into a big-endian verbatim string
// chunk buffer (`size` stock payload bytes followed by `slack` extra bytes).
// Returns the number of entries rewritten (in place or appended in slack).
uint32_t ApplyUiStringOverridesToBuffer(uint8_t* buffer, uint32_t size, uint32_t slack,
                                        std::string_view path);

}  // namespace lavender_shift::ui
