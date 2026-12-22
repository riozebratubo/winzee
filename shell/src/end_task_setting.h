// Windows' "End task" setting (its taskbar's right-click End task), wherever
// this Windows keeps it. Read by the task buttons' menu (src/tasks.cpp
// end_task_target) and switched from Winzee's settings, Advanced
// (src/settings_ui.cpp).
//
// Where it is (HKCU, a REG_DWORD TaskbarEndTask, 1 on; no Microsoft document
// says so -- from third-party guides, checked on 26300.9974):
//   - Windows 11 22621 / 22631 from .2361 (the "Moment 4" update), 24H2,
//     25H2, 26xxx: Software\Microsoft\Windows\CurrentVersion\Explorer\
//     Advanced\TaskbarDeveloperSettings.
//   - Dev Channel preview builds 23466 and on (2023), before it was renamed:
//     Software\Microsoft\Windows\CurrentVersion\DeveloperSettings.
//   - Windows 10, Windows 11 before Moment 4: none. Winzee's menu still
//     follows the value (kept where a later Windows reads it), which Windows'
//     own taskbar ignores there.
// The key Windows has made wins; with neither made yet, the build decides.
// Frame thread.
#pragma once

#include <string>

namespace wz {
namespace end_task_setting {

bool on();
// Written where this Windows reads it; false when the write failed (logged).
bool set(bool on);
// Where Windows' Settings shows it, as words for a hint ("Settings > System >
// Advanced"); "" when this Windows has no such setting.
std::string windows_page();

} // namespace end_task_setting
} // namespace wz
