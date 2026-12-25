#pragma once

#include <functional>
#include <string>

namespace rex::ui {
class Presenter;
}

namespace lavender_shift::ui {

using BugReportToastFn =
    std::function<void(std::string heading, std::string title, std::string detail)>;

void SaveBugReportPair(rex::ui::Presenter* presenter, BugReportToastFn post_toast = {});
void WaitForBugReportCapture();

}  // namespace lavender_shift::ui
