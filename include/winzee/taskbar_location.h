// Windows 11's taskbar location (HKCU\...\Explorer\Advanced\TaskbarLocation,
// a screen edge), set to winzee's bar's edge while winzee's bars stand in for
// Windows' taskbar.
//
// Why (tested): Quick Settings (Win+A) reads this value as it
// opens, so it opens by winzee's bar. The Notification Center (Win+N) does
// not follow it. Explorer, which watches the key, is answered the user's own
// value by winzee.dll's RegGetValueW hook (src/core/hooks.cpp,
// src/core/location.h): its taskbars stay put.
//
// The user's own value is kept in HKCU\Software\Winzee\TaskbarPrevLocation
// (kLocationAbsent when there was none) and put back by RestoreTaskbarLocation
// -- from winzee.dll when Windows' taskbar is shown again, and from
// winzee_install (--restore-taskbar, --uninstall), so a crash cannot leave it.
//
// Shared by winzee.dll and winzee_install.exe.
#pragma once

#include "winzee/common.h"

namespace wz {

inline constexpr wchar_t kRegTaskbarPrevLocation[] = L"TaskbarPrevLocation";
inline constexpr wchar_t kAdvancedKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced";
inline constexpr wchar_t kTaskbarLocationValue[] = L"TaskbarLocation";

inline constexpr DWORD kLocationNotSaved = 0xFFFFFFFF;   // nothing saved: winzee has not changed it
inline constexpr DWORD kLocationAbsent   = 0xFFFFFFFE;   // saved: the user had no value (Windows' default, the bottom)

// The value `name` in HKCU\`sub`, read without RegGetValueW; `fallback` when absent.
inline DWORD QueryHkcuDword(const wchar_t* sub, const wchar_t* name, DWORD fallback)
{
    HKEY k = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, sub, 0, KEY_QUERY_VALUE, &k) != ERROR_SUCCESS)
        return fallback;
    DWORD type = 0, value = 0, size = sizeof value;
    const LONG r = RegQueryValueExW(k, name, nullptr, &type, reinterpret_cast<BYTE*>(&value), &size);
    RegCloseKey(k);
    return r == ERROR_SUCCESS && type == REG_DWORD ? value : fallback;
}

// The user's own location as saved, kLocationNotSaved when winzee has not
// changed it (then the registry holds the user's own).
inline DWORD SavedTaskbarLocation()
{
    return QueryHkcuDword(kRegRoot, kRegTaskbarPrevLocation, kLocationNotSaved);
}

// The user's own location saved (kLocationAbsent when they had none) and
// returned -- never over an earlier save: after a crash the registry holds
// winzee's edge, not the user's. kLocationNotSaved when it could not be
// saved: the caller then leaves the location alone -- written over all the
// same, a crash or an uninstall had nothing to put back, and the user's own
// was lost.
inline DWORD SaveTaskbarLocation()
{
    DWORD saved = SavedTaskbarLocation();
    if (saved == kLocationNotSaved) {
        saved = QueryHkcuDword(kAdvancedKey, kTaskbarLocationValue, kLocationAbsent);
        if (!WriteRegDword(kRegTaskbarPrevLocation, saved))
            return kLocationNotSaved;
    }
    return saved;
}

// The location set to `edge` (ABE_*). SaveTaskbarLocation first.
inline void WriteTaskbarLocation(DWORD edge)
{
    RegSetKeyValueW(HKEY_CURRENT_USER, kAdvancedKey, kTaskbarLocationValue, REG_DWORD, &edge, sizeof edge);
}

// Puts the user's own location back and forgets it. True when there was one.
inline bool RestoreTaskbarLocation()
{
    const DWORD saved = SavedTaskbarLocation();
    if (saved == kLocationNotSaved)
        return false;
    // Forgotten only once it is back: not written, it is still the user's own,
    // and the registry holds winzee's edge.
    const LSTATUS put = saved == kLocationAbsent
                            ? RegDeleteKeyValueW(HKEY_CURRENT_USER, kAdvancedKey, kTaskbarLocationValue)
                            : RegSetKeyValueW(HKEY_CURRENT_USER, kAdvancedKey, kTaskbarLocationValue, REG_DWORD, &saved,
                                              sizeof saved);
    if (put == ERROR_SUCCESS || (saved == kLocationAbsent && put == ERROR_FILE_NOT_FOUND))
        RegDeleteKeyValueW(HKEY_CURRENT_USER, kRegRoot, kRegTaskbarPrevLocation);
    return true;
}

} // namespace wz
