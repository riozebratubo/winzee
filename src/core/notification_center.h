// Windows' Notification Center (Win+N) by winzee's bar at the top.
// Three parts, each following what it can see:
//   - winzee_xaml.dll in ShellExperienceHost (src/xaml) lays its XAML out
//     from the top or as Windows does, by the window region its window has;
//   - Explorer's shell sets that region (twinui.pcshell.dll): hooks.cpp sets
//     it mirrored -- a band from the top -- when ShouldMirror() says so;
//   - this module attaches winzee_xaml.dll to ShellExperienceHost (XAML
//     Diagnostics), once per process, when the Notification Center should
//     follow winzee's bar.
// Windows' own Notification Center untouched while any part is missing: a
// region is mirrored only for a process winzee_xaml.dll was attached to.
#pragma once

#include "winzee/common.h"

namespace winzee::notification_center {

// Whether the Notification Center should open by winzee's bar now: the bar at
// the top (location::FlyoutsAtTop) and Windows' own Notification Center
// wanted (not winzee's own calendar, IpcFlyoutEdge.windowsCalendar).
bool Wanted();
void SetWindowsCalendar(bool windows);
// Whether Win+N is Windows' (true) or winzee's own calendar's. Any thread.
bool WindowsCalendar();

// Whether a region Explorer sets on a window of ShellExperienceHost process
// `pid` should be set mirrored: Wanted() and winzee_xaml.dll attached there.
// From the region hook (any thread): a process not attached yet is attached
// (on a thread of its own), its regions mirrored once it is.
bool ShouldMirror(DWORD pid);

// The state changed (location, the setting): ShellExperienceHost, if running,
// is attached when Wanted(). Link thread.
void Update();

} // namespace winzee::notification_center
