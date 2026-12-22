// Winzoo's PathUtil.h, copied for the jump list code.
#pragma once
#include <windows.h>
// shellapi.h MUST come before shlobj.h: shlobj.h reaches shldisp.h (via
// shlguid.h), and IShellDispatch2::ShellExecute only compiles when shellapi's
// ShellExecute->ShellExecuteW macro is already defined there, so the method
// declaration and its call sites (LaunchHelper.cpp) get renamed consistently.
#include <shellapi.h>
#include <shlobj.h>
#include <appmodel.h>   // GetApplicationUserModelId (GetProcessAumid)
#include <string>

// Long-path-safe process/module path queries. The manifest declares
// longPathAware, so paths can exceed MAX_PATH; these helpers size their
// buffers to the NT path limit (32767 chars) instead of silently truncating.
// All return an empty string on failure.

// Winzee: MAX_PATH first, the long buffer only when Windows says the path
// needs it -- 64 KB were allocated and cleared for every ask before, and the
// tracker, the icons and End task each had this loop of their own.
inline std::wstring GetProcessImagePath(HANDLE hProc)
{
    if (!hProc) return {};
    std::wstring buf(MAX_PATH, L'\0');
    for (;;) {
        DWORD len = static_cast<DWORD>(buf.size());
        if (QueryFullProcessImageNameW(hProc, 0, buf.data(), &len)) {
            buf.resize(len);
            return buf;
        }
        if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || buf.size() >= 32767)
            return {};
        buf.resize(32767);
    }
}

// Image path of the process owning `hwnd`.
inline std::wstring GetWindowProcessPath(HWND hwnd)
{
    if (!hwnd) return {};
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (!pid) return {};
    HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!hProc) return {};
    std::wstring path = GetProcessImagePath(hProc);
    CloseHandle(hProc);
    return path;
}

// Winzee: a packaged app's AppUserModelID, from its process (Windows Terminal,
// Store apps: their windows often carry none of their own); "" for an
// unpackaged one, or a process that cannot be opened. One reading for the
// task buttons, the pins and the jump lists (each had its own).
inline std::wstring GetProcessAumid(DWORD pid)
{
    std::wstring id;
    if (HANDLE p = pid ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid) : nullptr) {
        wchar_t buf[APPLICATION_USER_MODEL_ID_MAX_LENGTH];
        UINT32  n = APPLICATION_USER_MODEL_ID_MAX_LENGTH;
        if (GetApplicationUserModelId(p, &n, buf) == ERROR_SUCCESS && n > 1)
            id.assign(buf, n - 1);   // n counts the terminating null
        CloseHandle(p);
    }
    return id;
}

// Full path of this process's own executable. MAX_PATH first, as the image
// path above: the long buffer only when the path filled that one (a result
// as long as the buffer is a path cut short).
inline std::wstring GetOwnExePath()
{
    std::wstring buf(MAX_PATH, L'\0');
    for (;;) {
        const DWORD n = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
        if (!n) return {};
        if (n < buf.size()) {
            buf.resize(n);
            return buf;
        }
        if (buf.size() >= 32767) return {};
        buf.resize(32767);
    }
}

// Whether a file there is quick to reach: on a fixed or RAM drive of this
// machine ("C:\..."). A share ("\\server\..."), a mapped or removable drive,
// a device path or anything else may wait a network timeout or a disk
// spinning up -- not to be touched on the frame thread. Asks no disk itself:
// GetDriveType of a drive letter's root answers from the mount table.
inline bool IsQuickLocalPath(const std::wstring& path)
{
    if (path.size() < 3 || path[1] != L':' || (path[2] != L'\\' && path[2] != L'/'))
        return false;
    const wchar_t root[] = { path[0], L':', L'\\', L'\0' };
    const UINT    type   = GetDriveTypeW(root);
    return type == DRIVE_FIXED || type == DRIVE_RAMDISK;
}

// Known-folder path via SHGetKnownFolderPath — unlike the legacy
// SHGetFolderPathW/CSIDL API this is not capped at MAX_PATH, so it matches the
// long-path handling above.
inline std::wstring GetKnownFolder(REFKNOWNFOLDERID id)
{
    PWSTR p = nullptr;
    std::wstring out;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &p)) && p)
        out = p;
    if (p) CoTaskMemFree(p);
    return out;
}
