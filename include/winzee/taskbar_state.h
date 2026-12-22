// Saving and restoring the Windows taskbar's auto-hide state.
//
// Hiding Shell_TrayWnd alone does not give its screen space back: Explorer
// keeps the work area reserved for a bar nobody can see. Switching the bar to
// auto-hide (ABM_SETSTATE) releases it. That is a persisted user setting
// (StuckRects3), so the state from before winzee touched it is kept in
// HKCU\Software\Winzee\TaskbarPrevState and put back by RestoreTaskbarState()
// — from the core, or from winzee_install on uninstall, which works even when a
// crash left the bar auto-hidden.
//
// Shared by winzee.dll (in Explorer) and winzee_install.exe (cross-process:
// SHAppBarMessage talks to Shell_TrayWnd by message, so both work).
#pragma once

#include "winzee/common.h"
#include <shellapi.h>

namespace wz {

// DWORD. The ABM_GETSTATE value from before winzee set ABS_AUTOHIDE. Absent
// when winzee has nothing to undo (never touched it, or the user already had
// auto-hide on).
inline constexpr wchar_t kRegTaskbarPrevState[] = L"TaskbarPrevState";

// DWORD. 0 = inject but leave the Win11 taskbar alone (debugging aid).
// Default 1.
inline constexpr wchar_t kRegHideTaskbar[] = L"HideTaskbar";

inline constexpr DWORD kNoSavedState = 0xFFFFFFFF;

// Switch the primary taskbar to auto-hide, remembering what it was. A value
// saved by an earlier run is never overwritten: after a crash the bar is
// already auto-hidden by us, and that is not the user's real setting.
// True when it switched it; false when it was auto-hide already.
inline bool SaveAndSetTaskbarAutoHide(HWND tray)
{
    APPBARDATA abd = { sizeof(abd) };
    abd.hWnd = tray;
    const UINT state = static_cast<UINT>(SHAppBarMessage(ABM_GETSTATE, &abd));
    if (state & ABS_AUTOHIDE)
        return false;   // already auto-hide: either the user's choice or ours from before

    if (ReadRegDword(kRegTaskbarPrevState, kNoSavedState) == kNoSavedState)
        WriteRegDword(kRegTaskbarPrevState, state);

    abd.lParam = state | ABS_AUTOHIDE;
    SHAppBarMessage(ABM_SETSTATE, &abd);
    return true;
}

// Put the saved state back and, with `forget`, forget it -- but only once
// Explorer's bar has it (waited for up to 3 s): a restore Explorer dropped,
// forgotten all the same, left auto-hide on with nothing remembered, which the
// next hide took for the user's own choice (the uninstall's
// restore, then Explorer killed, came back auto-hidden). True when there was
// one to restore. `tray` may be null: Shell_TrayWnd is looked up. winzee.dll
// passes forget=false (it cannot wait on Explorer's thread) and forgets on a
// timer, by TaskbarStateRestored.
inline bool RestoreTaskbarState(HWND tray = nullptr, bool forget = true)
{
    const DWORD prev = ReadRegDword(kRegTaskbarPrevState, kNoSavedState);
    if (prev == kNoSavedState)
        return false;

    if (!tray)
        tray = FindWindowW(L"Shell_TrayWnd", nullptr);
    if (!tray)
        return true;   // no Explorer to take it: kept for the next one
    APPBARDATA abd = { sizeof(abd) };
    abd.hWnd   = tray;
    abd.lParam = prev;
    SHAppBarMessage(ABM_SETSTATE, &abd);
    if (forget) {
        for (int i = 0; i < 30; ++i) {
            APPBARDATA q = { sizeof(q) };
            q.hWnd = tray;
            const UINT now = static_cast<UINT>(SHAppBarMessage(ABM_GETSTATE, &q));
            if ((now & ABS_AUTOHIDE) == (prev & ABS_AUTOHIDE)) {
                RegDeleteKeyValueW(HKEY_CURRENT_USER, kRegRoot, kRegTaskbarPrevState);
                break;
            }
            Sleep(100);
            if (i % 10 == 9)
                SHAppBarMessage(ABM_SETSTATE, &abd);   // asked again
        }
    }
    return true;
}

// Whether Explorer's bar has the saved state's auto-hide now; true when there
// is nothing saved. Forgets the saved state when it has.
inline bool TaskbarStateRestored(HWND tray)
{
    const DWORD prev = ReadRegDword(kRegTaskbarPrevState, kNoSavedState);
    if (prev == kNoSavedState)
        return true;
    APPBARDATA abd = { sizeof(abd) };
    abd.hWnd = tray;
    const UINT now = static_cast<UINT>(SHAppBarMessage(ABM_GETSTATE, &abd));
    if ((now & ABS_AUTOHIDE) != (prev & ABS_AUTOHIDE))
        return false;
    RegDeleteKeyValueW(HKEY_CURRENT_USER, kRegRoot, kRegTaskbarPrevState);
    return true;
}

} // namespace wz
