#include "ui/ui_strings.h"

#include <algorithm>
#include <map>
#include <mutex>
#include <utility>

#ifndef LAVENDER_UI_STRINGS_NO_GUEST_HOOKS
#include <fmt/format.h>
#include <rex/cvar.h>
#include <rex/ppc/context.h>

#include "diagnostics.h"
#include "guest_memory.h"
#endif

namespace lavender_shift::ui {
namespace {

constexpr uint32_t kUiStringChunkMaximumBytes = 4u * 1024u * 1024u;
constexpr uint32_t kMaximumEntries = 4096u;

std::mutex g_mutex;
// table (lower case) -> key -> text
std::map<std::string, std::map<uint16_t, std::u16string>, std::less<>> g_strings;

std::string Lower(std::string_view text) {
  std::string lower(text);
  for (char& c : lower) {
    if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
  }
  return lower;
}

// The table name at the end of a path ("game:\media\...\AN_PauseMenu.str").
std::string TableName(std::string_view path) {
  const size_t slash = path.find_last_of("\\/:");
  return Lower(slash == std::string_view::npos ? path : path.substr(slash + 1));
}

uint16_t LoadBeU16(const uint8_t* ptr) {
  return static_cast<uint16_t>((uint16_t(ptr[0]) << 8) | ptr[1]);
}

uint32_t LoadBeU32(const uint8_t* ptr) {
  return (uint32_t(LoadBeU16(ptr)) << 16) | LoadBeU16(ptr + 2u);
}

void StoreBeU16(uint8_t* ptr, uint16_t value) {
  ptr[0] = uint8_t(value >> 8);
  ptr[1] = uint8_t(value);
}

void StoreBeU32(uint8_t* ptr, uint32_t value) {
  StoreBeU16(ptr, uint16_t(value >> 16));
  StoreBeU16(ptr + 2u, uint16_t(value));
}

}  // namespace

void SetUiString(std::string_view table, uint16_t key, std::u16string text, bool replace) {
  std::lock_guard lock(g_mutex);
  auto& strings = g_strings[TableName(table)];
  if (replace || !strings.contains(key)) strings[key] = std::move(text);
}

void ClearUiStrings(std::string_view table) {
  std::lock_guard lock(g_mutex);
  g_strings.erase(TableName(table));
}

std::vector<UiStringOverride> UiStringsFor(std::string_view path) {
  std::vector<UiStringOverride> overrides;
  std::lock_guard lock(g_mutex);
  const auto table = g_strings.find(TableName(path));
  if (table == g_strings.end()) return overrides;
  for (const auto& [key, text] : table->second) overrides.push_back({key, text});
  return overrides;
}

uint32_t StringTableSlack(std::string_view path) {
  uint32_t slack = 0;
  for (const auto& entry : UiStringsFor(path)) {
    slack += 2u * uint32_t(entry.text.size() + 1u);
  }
  // Room to align the first appended string to a 2-byte UTF-16 boundary.
  return slack ? slack + 2u : 0u;
}

std::u16string Utf8ToUtf16(std::string_view text) {
  std::u16string out;
  for (size_t i = 0; i < text.size();) {
    const auto byte = static_cast<unsigned char>(text[i]);
    uint32_t code = 0xFFFD;
    size_t length = 1;
    if (byte < 0x80) {
      code = byte;
    } else if ((byte >> 5) == 0x6 && i + 1 < text.size()) {
      code = ((byte & 0x1Fu) << 6) | (static_cast<unsigned char>(text[i + 1]) & 0x3Fu);
      length = 2;
    } else if ((byte >> 4) == 0xE && i + 2 < text.size()) {
      code = ((byte & 0x0Fu) << 12) | ((static_cast<unsigned char>(text[i + 1]) & 0x3Fu) << 6) |
             (static_cast<unsigned char>(text[i + 2]) & 0x3Fu);
      length = 3;
    } else if ((byte >> 3) == 0x1E && i + 3 < text.size()) {
      code = ((byte & 0x07u) << 18) | ((static_cast<unsigned char>(text[i + 1]) & 0x3Fu) << 12) |
             ((static_cast<unsigned char>(text[i + 2]) & 0x3Fu) << 6) |
             (static_cast<unsigned char>(text[i + 3]) & 0x3Fu);
      length = 4;
    }
    if (code >= 0x10000u && code <= 0x10FFFFu) {
      code -= 0x10000u;
      out.push_back(char16_t(0xD800u + (code >> 10)));
      out.push_back(char16_t(0xDC00u + (code & 0x3FFu)));
    } else {
      out.push_back(char16_t(code > 0xFFFFu ? 0xFFFDu : code));
    }
    i += length;
  }
  return out;
}

uint32_t ApplyUiStringOverridesToBuffer(uint8_t* buffer, uint32_t size, uint32_t slack,
                                        std::string_view path) {
  const auto overrides = UiStringsFor(path);
  if (overrides.empty() || buffer == nullptr || size < 12u || size > kUiStringChunkMaximumBytes) {
    return 0u;
  }
  // Find the 0xFFFF sentinel in the ascending 6-byte {u16 hash, u32 utf16_off}
  // entry table; anything malformed leaves the chunk untouched.
  uint32_t count = 0;
  uint16_t previous_hash = 0;
  for (;; ++count) {
    if (count > kMaximumEntries || 6ull * (count + 1ull) > size) {
      return 0u;
    }
    const uint16_t hash = LoadBeU16(buffer + 6u * count);
    if (count && hash < previous_hash) {
      return 0u;
    }
    if (hash == 0xFFFFu) {
      break;
    }
    previous_hash = hash;
  }
  const uint32_t sentinel_off = 6u * count;
  const uint32_t pool_off = 6u * (count + 1u);
  if (pool_off + 2ull * LoadBeU32(buffer + sentinel_off + 2u) > size) {
    return 0u;
  }

  // Appended strings start on a 2-byte UTF-16 boundary after the stock pool.
  uint32_t append_off = size + ((size - pool_off) & 1u);
  const uint32_t limit_off = size + slack;
  uint32_t rewritten = 0u;

  for (const auto& entry : overrides) {
    uint32_t index = 0;
    while (index < count && LoadBeU16(buffer + 6u * index) != entry.key) ++index;
    if (index == count) {
      continue;
    }
    const uint32_t start_off = pool_off + 2u * LoadBeU32(buffer + 6u * index + 2u);
    uint32_t stock_length = 0;
    while (start_off + 2u * stock_length + 2u <= size &&
           LoadBeU16(buffer + start_off + 2u * stock_length) != 0u) {
      ++stock_length;
    }
    const uint32_t needed = 2u * uint32_t(entry.text.size() + 1u);
    const char* mode = "no_room";
    uint32_t write_off = 0u;
    if (entry.text.size() <= stock_length && start_off + 2u * stock_length + 2u <= size) {
      write_off = start_off;
      mode = "in_place";
    } else if (append_off + needed <= limit_off) {
      write_off = append_off;
      append_off += needed;
      StoreBeU32(buffer + 6u * index + 2u, (write_off - pool_off) / 2u);
      // The 0xFFFF sentinel holds the UTF-16 offset of the pool's last terminator.
      StoreBeU32(buffer + sentinel_off + 2u, (append_off - pool_off) / 2u - 1u);
      mode = "appended";
    }
    if (write_off != 0u) {
      for (char16_t character : entry.text) {
        StoreBeU16(buffer + write_off, uint16_t(character));
        write_off += 2u;
      }
      StoreBeU16(buffer + write_off, 0u);
      ++rewritten;
    }
#ifndef LAVENDER_UI_STRINGS_NO_GUEST_HOOKS
    lavender_shift::diagnostics::RecordEvent(
        "ui.string.override",
        {{"table", std::string(path)},
         {"key", fmt::format("{:04X}", entry.key)},
         {"stock_length", std::to_string(stock_length)},
         {"length", std::to_string(entry.text.size())},
         {"mode", mode}});
#else
    (void)mode;
#endif
  }
  return rewritten;
}

}  // namespace lavender_shift::ui

#ifndef LAVENDER_UI_STRINGS_NO_GUEST_HOOKS

REXCVAR_DEFINE_BOOL(lavender_ui_strings_trace, false, "Mods",
                    "Record ui.string_table.* diagnostic events as FH2 loads .str tables")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);

namespace {

thread_local std::string g_ui_string_current_path;
thread_local uint32_t g_ui_string_chunk_slack = 0u;

std::string Hex32(uint32_t value) { return fmt::format("{:08X}", value); }

}  // namespace

// FH2 TU2 0x82E39EC0 (in sub_82E39E48, immediately after ".str" append):
// r1 + 96 is the MSVC std::string full VFS path (+0 inline buf / ptr, +16 len, +20 cap).
void LavenderUiStringTableLoad(PPCRegister& r1) {
  using namespace lavender_shift::guest;
  const uint32_t object = r1.u32 + 96u;
  if (!Readable(object, 24u)) {
    g_ui_string_current_path.clear();
    return;
  }
  const uint32_t capacity = LoadU32(object + 20u);
  const uint32_t length = std::min(LoadU32(object + 16u), 160u);
  const uint32_t data = capacity >= 16u ? LoadU32(object) : object;
  std::string path;
  if (Readable(data, length)) {
    path.reserve(length);
    for (uint32_t index = 0; index < length; ++index) {
      path.push_back(static_cast<char>(LoadU8(data + index)));
    }
  }
  g_ui_string_current_path = path;
  if (REXCVAR_GET(lavender_ui_strings_trace)) {
    lavender_shift::diagnostics::RecordEvent(
        "ui.string_table.load", {{"address", "82E39EC0"}, {"path", path}});
  }
}

// FH2 TU2 0x82E35E14 (in sub_82E35CC8, before allocator call bl 0x8241AAD0):
// r3 = chunk alloc size, r26 = verbatim/ownership flag. Add slack for
// replacements longer than the stock UTF-16 pool when r26 != 0.
void LavenderSizeUiStringChunk(PPCRegister& r3, PPCRegister& r26) {
  g_ui_string_chunk_slack = 0u;
  if (r26.u32 == 0u) {
    return;
  }
  const uint32_t slack = lavender_shift::ui::StringTableSlack(g_ui_string_current_path);
  constexpr uint32_t kMaxChunkBytes = 4u * 1024u * 1024u;
  if (slack != 0u && r3.u32 <= kMaxChunkBytes) {
    r3.u64 = uint64_t(r3.u32) + slack;
    g_ui_string_chunk_slack = slack;
  }
}

// FH2 TU2 0x82E35E5C (in sub_82E35CC8, immediately after bctrl stream read):
// r3 = bytes read, r26 = verbatim flag, r29 = payload length (orig - 8),
// r30 = payload start (alloc + 8), r31 = 20B chunk handle.
void LavenderTraceUiStringTableChunk(PPCRegister& r3, PPCRegister& r26, PPCRegister& r29,
                                     PPCRegister& r30, PPCRegister& r31) {
  using namespace lavender_shift::guest;
  const uint32_t slack = std::exchange(g_ui_string_chunk_slack, 0u);
  const uint32_t buffer = r30.u32;
  const uint32_t size = r29.u32;
  if (r26.u32 != 0u && r3.u32 == size && buffer != 0u && size >= 12u &&
      Readable(buffer, size + slack)) {
    lavender_shift::ui::ApplyUiStringOverridesToBuffer(Pointer(buffer), size, slack,
                                                       g_ui_string_current_path);
  }
  if (REXCVAR_GET(lavender_ui_strings_trace)) {
    lavender_shift::diagnostics::RecordEvent(
        "ui.string_table.chunk",
        {{"address", "82E35E5C"},
         {"table", g_ui_string_current_path},
         {"buffer", Hex32(buffer)},
         {"size", std::to_string(size)},
         {"slack", std::to_string(slack)},
         {"read", std::to_string(r3.u32)},
         {"handle", Hex32(r31.u32)},
         {"form", r26.u32 != 0u ? "verbatim" : "expanded"}});
  }
}

// FH2 TU2 0x82E39FCC (in sub_82E39E48, immediately after bl 0x82E35CC8):
// r3 = 20B chunk handle stored into CStringTableManager* at r27 + 96 + r30*4.
void LavenderUiStringTableParsed(PPCRegister& r3) {
  using namespace lavender_shift::guest;
  if (REXCVAR_GET(lavender_ui_strings_trace)) {
    const auto field = [&](uint32_t offset) {
      return Readable(r3.u32 + offset, 4u) ? Hex32(LoadU32(r3.u32 + offset))
                                           : std::string("00000000");
    };
    lavender_shift::diagnostics::RecordEvent(
        "ui.string_table.parsed",
        {{"address", "82E39FCC"},
         {"table", g_ui_string_current_path},
         {"handle", Hex32(r3.u32)},
         {"entries", field(4u)},
         {"pool", field(8u)},
         {"stream", field(12u)},
         {"offset", field(16u)}});
  }
}

#endif  // !LAVENDER_UI_STRINGS_NO_GUEST_HOOKS
