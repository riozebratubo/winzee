#pragma once

#include "winzee/common.h"

#include <cstdint>

namespace winzee {

HRESULT InstallHooks();
void    RemoveHooks();

// One line on the hooks as InstallHooks left them, for shell.log: Windows'
// build, the build the hooks were last checked on, and which are on, switched
// off (ipc.h kRegHooksOff) or could not be made. "" before InstallHooks.
const wchar_t* HooksNote();

// What Explorer is answered for TaskbarLocation (hooks.cpp): the user's own
// saved value (wz::SavedTaskbarLocation), or wz::kLocationNotSaved to read the
// registry as it is.
void SetTaskbarLocationAnswer(DWORD saved);

// The monitors changed: the SubtractRect hook's next few actions (Explorer's
// hidden taskbar strip left in its work areas) are told to shell.log again.
void SubtractRectNotesAgain();

// The shell's "next folder window goes on this monitor" (ipc.h IpcOpenFolder):
// the next folder window made in this Explorer opens on `monitor` (`work` its
// work area). Asked just before the folder is opened; the request's stamp is
// returned. FolderOpenReturned(stamp), once the open has returned: the window
// is due shortly, and a request no window took (Explorer put the folder in a
// tab, or the open failed) runs out instead of placing the next folder the
// user opens. A newer request is left alone.
uint64_t RequestFolderPlace(const RECT& monitor, const RECT& work);
void     FolderOpenReturned(uint64_t stamp);

} // namespace winzee
