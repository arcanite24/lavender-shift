#include "ui/session_overlay.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>

#include <imgui.h>
#include <rex/input/input.h>

#include "diagnostics/session_recorder.h"
#include "diagnostics/session_recorder_core.h"

namespace lavender_shift::ui {
namespace {

constexpr const char* kTagLabels[7] = {
    "[1] Visual/Shader",
    "[2] Missing Asset/Prop",
    "[3] Cockpit/Hands",
    "[4] HUD/UI4",
    "[5] Audio",
    "[6] Hitch/Perf",
    "[7] Gameplay/Camera",
};

constexpr const char* kTagSlugs[7] = {
    "visual_shader",
    "missing_asset",
    "cockpit_hands",
    "hud_ui4",
    "audio",
    "hitch_perf",
    "gameplay_camera",
};

}  // namespace

SessionOverlayDialog::SessionOverlayDialog(rex::ui::ImGuiDrawer* imgui_drawer)
    : ImGuiDialog(imgui_drawer) {}

void SessionOverlayDialog::SaveAndClose(bool use_default_general) {
  std::vector<std::string> tags;
  if (!use_default_general) {
    for (int i = 0; i < 7; ++i) {
      if (tag_checked_[size_t(i)]) tags.emplace_back(kTagSlugs[i]);
    }
  }
  if (tags.empty()) tags.emplace_back("general");
  if (!popup_bm_dir_.empty()) {
    diagnostics::SessionRecorderCore::UpdateBookmarkTagsAndNote(
        popup_bm_dir_, tags, use_default_general ? "" : note_buf_);
  }
  popup_open_ = false;
  popup_bm_dir_.clear();
  popup_bm_id_.clear();
  tag_checked_.fill(false);
  note_buf_[0] = '\0';
}

void SessionOverlayDialog::PollPadPopupControls() {
  uint16_t btns = 0u;
  if (!diagnostics::session_recorder::PollPadButtonsForUi(btns)) {
    prev_pad_buttons_ = 0u;
    return;
  }
  const uint16_t prev = prev_pad_buttons_;
  prev_pad_buttons_ = btns;
  const auto pressed = [&](uint16_t mask) { return (btns & mask) != 0u && (prev & mask) == 0u; };
  if (pressed(rex::input::X_INPUT_GAMEPAD_DPAD_UP)) {
    focused_tag_ = (focused_tag_ + 6) % 7;
  } else if (pressed(rex::input::X_INPUT_GAMEPAD_DPAD_DOWN)) {
    focused_tag_ = (focused_tag_ + 1) % 7;
  } else if (pressed(rex::input::X_INPUT_GAMEPAD_A)) {
    tag_checked_[size_t(focused_tag_)] = !tag_checked_[size_t(focused_tag_)];
  } else if (pressed(rex::input::X_INPUT_GAMEPAD_START)) {
    SaveAndClose(false);
  } else if (pressed(rex::input::X_INPUT_GAMEPAD_B)) {
    SaveAndClose(true);
  }
}

void SessionOverlayDialog::OnDraw(ImGuiIO& io) {
  namespace sr = diagnostics::session_recorder;

  if (!popup_open_) {
    sr::PendingTagPopup pending{};
    if (sr::TakePendingTagPopup(pending) && !sr::IsHeadless()) {
      popup_open_ = true;
      popup_bm_dir_ = std::move(pending.bm_dir);
      popup_bm_id_ = std::move(pending.bm_id);
      popup_deep_ = pending.deep;
      popup_audio_only_ = pending.audio_only;
      tag_checked_.fill(false);
      if (popup_audio_only_) tag_checked_[4] = true;
      note_buf_[0] = '\0';
      focused_tag_ = popup_audio_only_ ? 4 : 0;
      prev_pad_buttons_ = 0u;
    }
  }

  sr::SessionBadgeSnapshot badge{};
  sr::GetBadgeSnapshot(badge);
  if (badge.recording && !badge.capture_hidden) {
    const int total_s = std::max(0, int(badge.elapsed_sec));
    const int mm = total_s / 60;
    const int ss = total_s % 60;
    char text[128]{};
    std::snprintf(text, sizeof(text), "REC %02d:%02d | %u BMs | %llu missing | %u hitches", mm, ss,
                  badge.bookmark_count, static_cast<unsigned long long>(badge.missing_count),
                  badge.hitch_count);
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x - 16.0f, 16.0f), ImGuiCond_Always,
                            ImVec2(1.0f, 0.0f));
    ImGui::SetNextWindowBgAlpha(0.72f);
    const ImGuiWindowFlags bflags = ImGuiWindowFlags_NoDecoration |
                                    ImGuiWindowFlags_AlwaysAutoResize |
                                    ImGuiWindowFlags_NoSavedSettings |
                                    ImGuiWindowFlags_NoFocusOnAppearing |
                                    ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoInputs;
    if (ImGui::Begin("##SessionRecBadge", nullptr, bflags)) {
      ImDrawList* dl = ImGui::GetWindowDrawList();
      const ImVec2 p = ImGui::GetCursorScreenPos();
      const float r = 5.0f;
      dl->AddCircleFilled(ImVec2(p.x + r, p.y + ImGui::GetTextLineHeight() * 0.5f), r,
                          IM_COL32(255, 72, 64, 255));
      ImGui::Dummy(ImVec2(r * 2.0f + 4.0f, ImGui::GetTextLineHeight()));
      ImGui::SameLine(0.0f, 2.0f);
      ImGui::TextUnformatted(text);
    }
    ImGui::End();
  }

  if (!popup_open_) return;

  PollPadPopupControls();
  if (!popup_open_) return;

  // Number keys 1..7 toggle tags when note box is not focused.
  if (!ImGui::GetIO().WantTextInput) {
    static constexpr ImGuiKey kDigitKeys[7] = {
        ImGuiKey_1, ImGuiKey_2, ImGuiKey_3, ImGuiKey_4, ImGuiKey_5, ImGuiKey_6, ImGuiKey_7,
    };
    for (int i = 0; i < 7; ++i) {
      if (ImGui::IsKeyPressed(kDigitKeys[i], false)) {
        tag_checked_[size_t(i)] = !tag_checked_[size_t(i)];
        focused_tag_ = i;
      }
    }
  }
  if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
    SaveAndClose(true);
    return;
  }

  ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f),
                          ImGuiCond_Always, ImVec2(0.5f, 0.5f));
  ImGui::SetNextWindowSize(ImVec2(400.0f, 0.0f), ImGuiCond_Always);
  ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.06f, 0.08f, 0.12f, 0.94f));
  ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.95f, 0.38f, 0.32f, 0.85f));
  const ImGuiWindowFlags pflags =
      ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoSavedSettings;
  const char* title = popup_audio_only_
                          ? "Quick Tag — Audio Clip###BmTagPop"
                          : (popup_deep_ ? "Quick Tag — Deep Bookmark###BmTagPop"
                                         : "Quick Tag — Bookmark###BmTagPop");
  if (ImGui::Begin(title, nullptr, pflags)) {
    ImGui::TextColored(ImVec4(0.75f, 0.82f, 0.92f, 1.0f), "Saved %s (already captured)",
                       popup_bm_id_.c_str());
    ImGui::Separator();
    for (int i = 0; i < 7; ++i) {
      const bool focused = (i == focused_tag_);
      if (focused) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.90f, 0.45f, 1.0f));
      ImGui::Checkbox(kTagLabels[i], &tag_checked_[size_t(i)]);
      if (focused) ImGui::PopStyleColor();
    }
    ImGui::Separator();
    ImGui::SetNextItemWidth(-1.0f);
    const bool enter_note = ImGui::InputTextWithHint("##bm_note", "Optional 1-line note...",
                                                     note_buf_, sizeof(note_buf_),
                                                     ImGuiInputTextFlags_EnterReturnsTrue);
    if (enter_note || ImGui::Button("Save (Enter / Start)") ||
        (!ImGui::GetIO().WantTextInput && ImGui::IsKeyPressed(ImGuiKey_Enter, false))) {
      SaveAndClose(false);
    } else {
      ImGui::SameLine();
      if (ImGui::Button("Skip [general] (Esc / B)")) {
        SaveAndClose(true);
      }
    }
  }
  ImGui::End();
  ImGui::PopStyleColor(2);
}

}  // namespace lavender_shift::ui
