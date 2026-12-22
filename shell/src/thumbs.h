// Live window thumbnails over task buttons (DwmRegisterThumbnail).
#pragma once

#include "winzee/ipc.h"

#include <string>

namespace wz {
namespace thumbs {

// A window's thumbnail toolbar (ITaskbarList3::ThumbBar*, from winzee.dll's
// task band): its buttons shown in a row under its preview, a click sent to
// the app as Windows' taskbar sends it (WM_COMMAND, THBN_CLICKED). Called
// inside the WM_COPYDATA that carries it, any thread: the icons are copied
// before it returns.
void on_buttons(const IpcThumbButtons& rec);
// Whether a thumbnail toolbar is kept for `hwnd` (frame thread): a destroyed
// window that has one is told to winzee.dll, which forgets it and answers
// with an empty toolbar (tasks.cpp).
bool has_buttons(HWND hwnd);
// Every toolbar forgotten (frame thread): a new winzee.dll said hello (a new
// Explorer), which knows none of them -- apps add theirs again.
void reset();

// The mouse came onto a task button / left it (TaskButton's hover).
void hover(const std::string& key, const std::string& screen);
void unhover(const std::string& key);
// At once: a click, a menu opening.
void hide();
// The windows changed (tasks.cpp's refresh): a preview that is up takes its
// window's title as it is now, and goes when its window has.
void windows_changed();

} // namespace thumbs
} // namespace wz
