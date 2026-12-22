// Win+key shortcuts sent to Windows as if typed: Win+N, Win+A, Win+Space
// (clock.cpp), Win+Arrow snaps (pins.cpp, a pin's snap layout). Marked as
// winzee's own input (kIpcInjectedInput): winzee.dll's Win key hook lets
// them through untouched.
#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace wz {
namespace win_keys {

// Exactly Win+`vk`: a Shift, Ctrl or Alt the user holds is let go first
// (Shift would make Win+Left Win+Shift+Left: the window to another monitor).
// Arrow keys are sent as the extended keys they are.
void win_plus(WORD vk);

} // namespace win_keys
} // namespace wz
