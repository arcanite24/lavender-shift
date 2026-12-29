#pragma once

#include <functional>
#include <string>

namespace rex::ui {
class Presenter;
}

namespace lavender_shift::ui {

using BugReportToastFn =
    std::function<void(std::string heading, std::string title, std::string detail)>;

enum class BookmarkCaptureKind {
  kQuick = 0,
  kDeep = 1,
  kAudioOnly = 2,
};

void SaveBugReportPair(rex::ui::Presenter* presenter, BugReportToastFn post_toast = {});
void CaptureSessionBookmark(rex::ui::Presenter* presenter, BookmarkCaptureKind kind,
                            BugReportToastFn post_toast = {});
void WaitForBugReportCapture();

}  // namespace lavender_shift::ui
