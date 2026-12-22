#include "src/win_keys.h"

#include "winzee/ipc.h"

#include "dil/runtime/dil_log.h"

namespace wz {
namespace win_keys {

void win_plus(WORD vk)
{
    // Marked as winzee's own: winzee.dll's Win key hook lets it through (a
    // Win+N meant for Windows while winzee's own calendar has the key).
    auto key = [](WORD k, bool up) {
        // The Win keys are extended keys too (E0 5B / E0 5C), as a keyboard
        // sends them and winzee.dll's own Win release does (link.cpp).
        const bool extended = k == VK_RCONTROL || k == VK_RMENU || k == VK_LEFT || k == VK_RIGHT || k == VK_UP ||
                              k == VK_DOWN || k == VK_LWIN || k == VK_RWIN;
        INPUT i{};
        i.type           = INPUT_KEYBOARD;
        i.ki.wVk         = k;
        i.ki.dwFlags     = (up ? KEYEVENTF_KEYUP : 0) | (extended ? KEYEVENTF_EXTENDEDKEY : 0);
        i.ki.dwExtraInfo = kIpcInjectedInput;
        return i;
    };
    // Exactly Win+key: a Shift, Ctrl or Alt the user holds (a Shift-click on
    // the clock) joined in and made another shortcut. Those held are let go
    // first -- and not pressed again after: a key let go by the user while
    // that injected press was on its way stayed down for Windows (a stuck
    // Shift) until pressed again. Let go here, the user's own release later
    // is a key-up with nothing down, which nobody acts on. A lone Alt let go
    // opens the menu bar of the window in front: an unassigned key (0xE8, as
    // pins.cpp's) goes between, so it was not alone.
    static const WORD kMods[] = { VK_LSHIFT, VK_RSHIFT, VK_LCONTROL, VK_RCONTROL, VK_LMENU, VK_RMENU };
    WORD held[6] = {};
    int  n_held  = 0;
    bool alt     = false;
    for (WORD m : kMods)
        if (::GetAsyncKeyState(m) & 0x8000)
        {
            held[n_held++] = m;
            alt |= m == VK_LMENU || m == VK_RMENU;
        }
    INPUT in[14];
    UINT  n = 0;
    if (alt)
    {
        in[n++] = key(0xE8, false);
        in[n++] = key(0xE8, true);
    }
    for (int i = 0; i < n_held; ++i)
        in[n++] = key(held[i], true);
    in[n++] = key(VK_LWIN, false);
    in[n++] = key(vk, false);
    in[n++] = key(vk, true);
    in[n++] = key(VK_LWIN, true);
    // Not all of it taken (input blocked by UIPI, a window of higher rights in
    // front; another thread's input in the way): nothing happened, and that
    // was never said.
    const UINT sent = ::SendInput(n, in, sizeof(INPUT));
    if (sent != n)
        dil::log_warning("winzee", "keys: Win+0x%02X: %u of %u key events sent (%lu)", (unsigned)vk, sent, n,
                         ::GetLastError());
}

} // namespace win_keys
} // namespace wz
