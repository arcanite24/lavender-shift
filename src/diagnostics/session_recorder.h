#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include "diagnostics/session_recorder_core.h"

namespace rex::input {
class InputSystem;
}

namespace lavender_shift::diagnostics::session_recorder {

enum class BookmarkTriggerKind {
  kQuick = 0,
  kDeep = 1,
  kAudioOnly = 2,
};

struct SessionBadgeSnapshot {
  bool recording = false;
  bool headless = false;
  bool capture_hidden = false;
  double elapsed_sec = 0.0;
  uint32_t bookmark_count = 0u;
  uint64_t missing_count = 0u;
  uint32_t hitch_count = 0u;
  uint32_t anomaly_count = 0u;
};

struct PendingTagPopup {
  std::filesystem::path bm_dir;
  std::string bm_id;
  bool deep = false;
  bool audio_only = false;
};

using TriggerBookmarkFn = std::function<void(BookmarkTriggerKind kind)>;

void InstallSessionRecorder(const std::filesystem::path& user_root,
                            rex::input::InputSystem* input_system,
                            TriggerBookmarkFn trigger_fn);
void UninstallSessionRecorder();

bool StartRecording(const std::filesystem::path& optional_dir = {});
void StopRecording();
bool IsRecording();
bool IsHeadless();
std::filesystem::path ActiveSessionDir();

void SetBadgeHiddenForCapture(bool hidden);
void GetBadgeSnapshot(SessionBadgeSnapshot& out);

// Creates a bookmark directory inside the active session (or returns empty if inactive).
std::filesystem::path BeginSessionBookmark(const SessionBookmarkMeta& meta, std::string* out_id);
// Records paired 10 s PCM snapshots from Native Audio and Xenos/Guest FMOD ringbuffer.
bool CapturePairedLast10sAudio(const std::filesystem::path& bm_dir,
                               uint32_t* out_native_frames = nullptr,
                               uint32_t* out_xenos_frames = nullptr);

void QueueTagPopup(const std::filesystem::path& bm_dir, const std::string& bm_id, bool deep,
                   bool audio_only);
bool TakePendingTagPopup(PendingTagPopup& out);
bool PollPadButtonsForUi(uint16_t& out_buttons);

}  // namespace lavender_shift::diagnostics::session_recorder
