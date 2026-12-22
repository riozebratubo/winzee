#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace wz {

// {8A3C4E7B-F291-4D05-B6A8-9E7C3F1D2A50}
// Winzee's COM CLSID, registered as a drive folder extension (registry.h) so
// Explorer loads it at startup. Regenerate with `uuidgen` or PowerShell [guid]::NewGuid() if you
// need a fresh one.
inline constexpr GUID CLSID_Winzee = {
    0x8a3c4e7b, 0xf291, 0x4d05,
    { 0xb6, 0xa8, 0x9e, 0x7c, 0x3f, 0x1d, 0x2a, 0x50 }
};

inline constexpr wchar_t kClsidStr[] =
    L"{8A3C4E7B-F291-4D05-B6A8-9E7C3F1D2A50}";

// File names (the core DLL lives next to the loader).
inline constexpr wchar_t kLoaderDll[] = L"winzee_loader.dll";
inline constexpr wchar_t kCoreDll[]   = L"winzee.dll";
inline constexpr char    kCoreStartupExport[] = "WzStartup";

// HKCU\Software\Winzee — per-user settings and state.
inline constexpr wchar_t kRegRoot[] = L"Software\\Winzee";

// DWORD. Non-zero = loader does nothing (manual kill switch).
inline constexpr wchar_t kRegDisabled[] = L"Disabled";

// DWORD. Incremented by the loader on every start, reset to 0 by the core once
// Explorer has survived kStableAfterMs. Reaching kCrashGuardLimit disables
// loading, so a crashing build cannot leave the user without a shell.
inline constexpr wchar_t kRegBootCount[] = L"BootCount";
inline constexpr DWORD   kCrashGuardLimit = 10;
inline constexpr DWORD   kStableAfterMs   = 60'000;

// Flags passed from the loader to WzStartup.
enum StartupFlags : DWORD {
    kStartupEarly = 0x1, // GetShellWindow() was NULL — early in shell startup.
};

using WzStartupFn = HRESULT(WINAPI*)(DWORD flags);

inline DWORD ReadRegDword(const wchar_t* name, DWORD fallback)
{
    DWORD value = 0, size = sizeof(value);
    if (RegGetValueW(HKEY_CURRENT_USER, kRegRoot, name,
                     RRF_RT_REG_DWORD, nullptr, &value, &size) == ERROR_SUCCESS)
        return value;
    return fallback;
}

// True when it was written (a caller that keeps something to undo later
// needs to know it is kept).
inline bool WriteRegDword(const wchar_t* name, DWORD value)
{
    return RegSetKeyValueW(HKEY_CURRENT_USER, kRegRoot, name,
                           REG_DWORD, &value, sizeof(value)) == ERROR_SUCCESS;
}

} // namespace wz
