#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>

#include <rex/ui/imgui_dialog.h>

namespace lavender_shift::ui {

// Always-attached lightweight ImGui overlay for Playtest Session Recorder:
// 1. Compact corner badge: `REC MM:SS | N BMs | M missing | H hitches`
//    (automatically hidden during lockstep dual captures so it is never in native.png).
// 2. Non-blocking Quick Tag Popup triggered AFTER instant-snap bookmark capture
//    (skipped automatically when lavender_session_headless=true).
class SessionOverlayDialog final : public rex::ui::ImGuiDialog {
 public:
  explicit SessionOverlayDialog(rex::ui::ImGuiDrawer* imgui_drawer);
  ~SessionOverlayDialog() override = default;

 protected:
  void OnDraw(ImGuiIO& io) override;

 private:
  void SaveAndClose(bool use_default_general);
  void PollPadPopupControls();

  bool popup_open_ = false;
  bool popup_deep_ = false;
  bool popup_audio_only_ = false;
  std::filesystem::path popup_bm_dir_;
  std::string popup_bm_id_;
  std::array<bool, 7> tag_checked_{};
  char note_buf_[256]{};
  int focused_tag_ = 0;
  uint16_t prev_pad_buttons_ = 0u;
};

}  // namespace lavender_shift::ui
