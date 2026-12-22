// Windows 11's own network icon, for winzee's tray: Windows 11
// draws its network, volume and battery icons in its own taskbar, with no
// Shell_NotifyIcon a tray can see -- winzee's tray had no network icon.
// Winzee draws one from WindowsUdk.UI.Shell.NetworkIcon, the WinRT class
// Windows' taskbar draws its own from (windowsudk.shellcommon.dll): the same
// glyphs and tooltip, live.
//
// The class is undocumented. Its shape, from Microsoft's public symbols for
// windowsudk.shellcommon.dll (cdb: the interfaces' vtables, in order) and
// checked at runtime (tools/netprobe):
//   INetworkIconStatics {F3785C6D-CB18-598D-AA7C-D6B50109A683}, after
//   IInspectable's six slots: 6 GetPrimaryIconInfo(out INetworkIconInfo),
//   7 add_PrimaryIconInfoChanged(handler, out token), 8 remove_...(token).
//   INetworkIconInfo {17332906-4607-544D-9509-45CF42383EFC}: five strings,
//   6 BackgroundGlyph, 7 ForegroundGlyph, 8 MiddleGlyph, 9 AltText,
//   10 ToolTipText. Glyphs are Segoe Fluent Icons code points, drawn stacked:
//   the background faint (Wi-Fi's full bars behind the signal), then the
//   middle and the foreground. (Ethernet, logged: foreground U+E839 alone.)
// Frame thread.
#pragma once

#include "winzee/ipc.h"

#include <functional>
#include <string>

namespace wz {
namespace network {

// Windows' network icon as winzee.dll reads it inside Explorer
// (IpcNetworkIcon): from the first one on, it is what the icon shows -- read
// in this process the class gave the wrong one (Ethernet while on Wi-Fi; see
// winzee/network_icon.h). Frame thread.
void from_explorer(const IpcNetworkIcon& rec);
// The Explorer whose winzee.dll sent it has ended (link.cpp): the shell's
// own reading again, until a new winzee.dll sends its own -- with none (the
// crash guard keeping it out) the icon froze at the old Explorer's last.
void explorer_gone();

struct State
{
    bool        valid = false;   // the class answered
    std::string background, middle, foreground;   // UTF-8 glyphs, "" none
    std::string tooltip;
};

// `changed` runs (frame thread) after each change of the state. Reads
// nothing itself: the state comes from winzee.dll (from_explorer), or from
// the shell's own reading once the link says there is none to wait for
// (own_needed, welcome, explorer_gone). Always true.
bool start(std::function<void()> changed);
// No winzee.dll to send a reading (none in Explorer, or it never took the
// Hello): the shell's own from now on, until one sends its own.
void own_needed();
// A Welcome came: whether its winzee.dll reads the network icon
// (IpcWelcome::networkIcon). False: the shell's own reading.
void welcome(bool explorer_reads);
void stop();
const State& state();

// A left click, as Windows' own network icon: Windows'
// list of networks to connect to (ms-availablenetworks:, Quick Settings' page).
void open_networks();
// The right-click menu's entries: 0 Network & internet settings, 1 Network
// connections (the adapters), 2 Network troubleshooter.
void open(int what);

} // namespace network
} // namespace wz
