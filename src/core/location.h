// Windows 11's taskbar location (include/winzee/taskbar_location.h): while
// winzee's bars stand in for Windows' taskbar, the value is winzee's bar's
// edge, so Quick Settings (Win+A, its own process, reads it as it opens)
// opens by winzee's bar. Otherwise the user's own. Link thread.
//
// Explorer is answered the user's own value meanwhile (hooks.cpp): its
// taskbars stay put. Letting them move to winzee's edge was tried
// and failed twice over: they fought winzee's bars over the
// edge for ~55 s (every screen flickering), and the Notification Center
// (Win+N) still opened at the bottom -- it does not follow this value.
//
// Winzee's edge is written once Explorer's taskbar is hidden
// (TaskbarHidden(true), after the bars applied it), and the user's own put
// back before it is shown again (TaskbarHidden(false), from
// taskbar::SetWanted).
#pragma once

#include "winzee/common.h"

namespace winzee::location {

inline constexpr DWORD kNoEdge = 0xFFFFFFFF;

// The edge (ABE_*) winzee's primary bar is on, as the shell said it
// (IpcFlyoutEdge); kNoEdge: Windows' own (a side or floating bar).
void SetEdge(DWORD edge);

// Explorer's taskbar is hidden for winzee's bars (true, once applied), or is
// about to be shown again (false, before it is).
void TaskbarHidden(bool hidden);

// Whether Windows' flyouts open by winzee's bar at the top now (winzee's edge
// is the top, Explorer's taskbar hidden for its bars). Any thread.
bool FlyoutsAtTop();

} // namespace winzee::location
