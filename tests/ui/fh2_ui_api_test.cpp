#include "ui/fh2_ui_api.h"
#include "ui/ui_strings.h"

#include <cassert>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

using lavender_shift::ui::Api;
using lavender_shift::ui::SceneHandle;
using lavender_shift::ui::Status;

namespace {

void PushBe16(std::vector<uint8_t>& out, uint16_t v) {
  out.push_back(uint8_t(v >> 8));
  out.push_back(uint8_t(v));
}

void PushBe32(std::vector<uint8_t>& out, uint32_t v) {
  PushBe16(out, uint16_t(v >> 16));
  PushBe16(out, uint16_t(v));
}

uint16_t ReadBe16(const std::vector<uint8_t>& buf, size_t off) {
  return static_cast<uint16_t>((uint16_t(buf[off]) << 8) | buf[off + 1]);
}

uint32_t ReadBe32(const std::vector<uint8_t>& buf, size_t off) {
  return (uint32_t(ReadBe16(buf, off)) << 16) | ReadBe16(buf, off + 2);
}

std::u16string ReadPoolUtf16(const std::vector<uint8_t>& buf, size_t pool_off, uint32_t char_off) {
  std::u16string out;
  size_t pos = pool_off + 2u * char_off;
  while (pos + 2u <= buf.size()) {
    const char16_t ch = static_cast<char16_t>(ReadBe16(buf, pos));
    if (ch == 0) break;
    out.push_back(ch);
    pos += 2u;
  }
  return out;
}

void TestUiApi() {
  Api api(2);
  SceneHandle scene;
  assert(api.SceneReady("pause_menu", 1, &scene) == Status::kOk);
  assert(api.SetText(scene, "title", "Lavender Shift") == Status::kOk);
  assert(api.AddMenuItem(scene, "demo", "Lavender Shift") == Status::kOk);
  assert(api.AddMenuItem(scene, "demo", "Duplicate") == Status::kDuplicateId);
  assert(api.SetVisible(scene, "title", true) == Status::kQueueFull);
  assert(api.Drain().size() == 2);
  assert(api.SetText(scene, "title", "old scene") == Status::kOk);
  assert(api.SetText(scene, std::string(129, 'x'), "too long") == Status::kInvalidArgument);

  SceneHandle replacement;
  assert(api.SceneReady("pause_menu", 2, &replacement) == Status::kOk);
  assert(api.Drain().empty());
  assert(api.SetText(scene, "title", "stale") == Status::kStaleScene);
  assert(api.SceneClosing(scene) == Status::kStaleScene);

  assert(api.AddMenuItem(replacement, "remove", "Remove") == Status::kOk);
  assert(api.SetText(replacement, "title", "queued") == Status::kOk);
  assert(api.RemoveComponent(replacement, "remove") == Status::kQueueFull);
  assert(api.Drain().size() == 2);
  assert(api.RemoveComponent(replacement, "remove") == Status::kOk);
  assert(api.SceneClosing(replacement) == Status::kOk);
  assert(api.Drain().empty());
  assert(api.SetText(replacement, "title", "closed") == Status::kStaleScene);

  assert(api.SceneReady("pause_menu", 1, &scene) == Status::kStaleScene);
  assert(api.SceneReady("pause_menu", 2, &scene) == Status::kStaleScene);
  assert(api.SceneReady("pause_menu", 3, &scene) == Status::kOk);
  assert(api.SetText(replacement, "title", "revived") == Status::kStaleScene);
  assert(api.AddMenuItem(scene, "remove", "fresh scene") == Status::kOk);
  assert(api.SceneClosing(scene) == Status::kOk);
}

void TestUiStringsAndSlackOverrides() {
  using namespace lavender_shift::ui;
  ClearUiStrings("AN_PauseMenu.str");
  assert(StringTableSlack("game:\\media\\StringTables\\AN_PauseMenu.str") == 0u);

  // UTF-8 -> UTF-16 including ASCII and BMP non-ASCII.
  assert(Utf8ToUtf16("PC SETTINGS") == u"PC SETTINGS");
  assert(Utf8ToUtf16("CAF\xC3\x89") == u"CAF\u00C9");

  // Register a shorter in-place override (0x1001) and a longer slack-appended
  // override (0x2002), plus verify replace=false yields to an existing override.
  SetUiString("AN_PauseMenu.str", 0x1001u, u"OK");
  SetUiString("an_pausemenu.str", 0x1001u, u"IGNORED", /*replace=*/false);
  SetUiString("AN_PauseMenu.str", 0x2002u, u"PHOTO MODE (F8 SAVES PNG)");

  const uint32_t slack = StringTableSlack("game:\\media\\StringTables\\an_pausemenu.str");
  assert(slack > 0u);

  // Build a verbatim LSB2 chunk:
  //   entry 0: hash 0x1001, utf16_off 0 -> "HELLO\0" (6 chars)
  //   entry 1: hash 0x2002, utf16_off 6 -> "PHOTO\0" (6 chars)
  //   sentinel: hash 0xFFFF, utf16_off 11 (index of final NUL terminator)
  std::vector<uint8_t> chunk;
  PushBe16(chunk, 0x1001u);
  PushBe32(chunk, 0u);
  PushBe16(chunk, 0x2002u);
  PushBe32(chunk, 6u);
  PushBe16(chunk, 0xFFFFu);
  PushBe32(chunk, 11u);
  const size_t pool_off = chunk.size();
  for (char16_t ch : std::u16string_view(u"HELLO")) PushBe16(chunk, uint16_t(ch));
  PushBe16(chunk, 0u);
  for (char16_t ch : std::u16string_view(u"PHOTO")) PushBe16(chunk, uint16_t(ch));
  PushBe16(chunk, 0u);

  const uint32_t stock_size = static_cast<uint32_t>(chunk.size());
  chunk.resize(stock_size + slack, 0u);

  const uint32_t rewritten = ApplyUiStringOverridesToBuffer(
      chunk.data(), stock_size, slack, "game:\\media\\StringTables\\AN_PauseMenu.str");
  assert(rewritten == 2u);

  // Entry 0 fits in place at offset 0.
  assert(ReadBe32(chunk, 2u) == 0u);
  assert(ReadPoolUtf16(chunk, pool_off, 0u) == u"OK");

  // Entry 1 was longer than "PHOTO", so it moved into the slack region and the
  // 0xFFFF sentinel advanced to the new final NUL terminator.
  const uint32_t moved_off = ReadBe32(chunk, 8u);
  assert(moved_off == 12u);
  assert(ReadPoolUtf16(chunk, pool_off, moved_off) == u"PHOTO MODE (F8 SAVES PNG)");
  const uint32_t sentinel_off = ReadBe32(chunk, 14u);
  assert(sentinel_off == moved_off + 25u);

  ClearUiStrings("AN_PauseMenu.str");
  assert(StringTableSlack("AN_PauseMenu.str") == 0u);
}

}  // namespace

int main() {
  TestUiApi();
  TestUiStringsAndSlackOverrides();
  std::cout << "fh2_ui_api and ui_strings slack override tests passed.\n";
  return 0;
}
