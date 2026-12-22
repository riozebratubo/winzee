// See notification_center.h.

#include "notification_center.h"
#include "location.h"

#include <aclapi.h>
#include <sddl.h>
#include <shlobj.h>
#include <tlhelp32.h>
#include <xamlom.h>

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <string>

extern HMODULE g_hModule;

namespace winzee::notification_center {
namespace {

// {6E1B2C4A-8D3F-4B7E-9A51-3C2D7F0E8B14}: src/xaml/main.cpp's CLSID_WinzeeTap.
constexpr CLSID CLSID_WinzeeTap = { 0x6e1b2c4a, 0x8d3f, 0x4b7e, { 0x9a, 0x51, 0x3c, 0x2d, 0x7f, 0x0e, 0x8b, 0x14 } };

std::atomic<bool>  g_windowsCalendar{ true };
std::atomic<DWORD> g_attached{ 0 };    // the ShellExperienceHost winzee_xaml.dll is in
std::atomic<DWORD> g_attaching{ 0 };   // ...or being attached to
// ...or could not be, and how many times in a row: tried again at its next
// region (an opening of the Notification Center), kAttachTries in all. Once
// was for good -- one asked while it was still starting, its XAML not up yet,
// stayed without winzee_xaml.dll until it ended, days later. The count written before
// the process it is of.
std::atomic<DWORD> g_failed{ 0 };
std::atomic<int>   g_failures{ 0 };
constexpr int      kAttachTries = 4;

void Log(const wchar_t* fmt, ...)
{
    wchar_t buf[400];
    int     n = swprintf_s(buf, L"[winzee] notification center: ");
    va_list ap;
    va_start(ap, fmt);
    _vsnwprintf_s(buf + n, _countof(buf) - n - 2, _TRUNCATE, fmt, ap);
    va_end(ap);
    wcscat_s(buf, L"\n");
    OutputDebugStringW(buf);
}

DWORD FindShellExperienceHost()
{
    DWORD  found = 0;
    HANDLE snap  = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE)
        return 0;
    DWORD session = 0;
    ProcessIdToSessionId(GetCurrentProcessId(), &session);
    PROCESSENTRY32W pe = { sizeof pe };
    for (BOOL ok = Process32FirstW(snap, &pe); ok && !found; ok = Process32NextW(snap, &pe)) {
        DWORD s = 0;
        if (_wcsicmp(pe.szExeFile, L"ShellExperienceHost.exe") == 0 && ProcessIdToSessionId(pe.th32ProcessID, &s) &&
            s == session)
            found = pe.th32ProcessID;
    }
    CloseHandle(snap);
    return found;
}

// Read + execute for packaged apps (ShellExperienceHost runs in an app
// container), added to the file's own DACL.
DWORD GrantAppPackages(const std::wstring& path)
{
    PACL                 old = nullptr;
    PSECURITY_DESCRIPTOR sd  = nullptr;
    DWORD r = GetNamedSecurityInfoW(path.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, &old,
                                    nullptr, &sd);
    if (r != ERROR_SUCCESS)
        return r;
    PSID all = nullptr, restricted = nullptr;
    if (!ConvertStringSidToSidW(L"S-1-15-2-1", &all) ||          // ALL APPLICATION PACKAGES
        !ConvertStringSidToSidW(L"S-1-15-2-2", &restricted)) {   // ALL RESTRICTED APPLICATION PACKAGES
        r = GetLastError();
        if (all)
            LocalFree(all);
        LocalFree(sd);
        return r ? r : ERROR_INVALID_SID;
    }
    EXPLICIT_ACCESSW ea[2] = {};
    PSID             sids[2] = { all, restricted };
    for (int i = 0; i < 2; ++i) {
        ea[i].grfAccessPermissions = GENERIC_READ | GENERIC_EXECUTE;
        ea[i].grfAccessMode        = GRANT_ACCESS;
        ea[i].grfInheritance       = NO_INHERITANCE;
        ea[i].Trustee.TrusteeForm  = TRUSTEE_IS_SID;
        ea[i].Trustee.TrusteeType  = TRUSTEE_IS_WELL_KNOWN_GROUP;
        ea[i].Trustee.ptstrName    = static_cast<LPWSTR>(sids[i]);
    }
    PACL updated = nullptr;
    r = SetEntriesInAclW(2, ea, old, &updated);
    if (r == ERROR_SUCCESS)
        r = SetNamedSecurityInfoW(const_cast<LPWSTR>(path.c_str()), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION,
                                  nullptr, nullptr, updated, nullptr);
    if (updated)
        LocalFree(updated);
    LocalFree(all);
    LocalFree(restricted);
    LocalFree(sd);
    return r;
}

// The DLL to attach: a copy of winzee_xaml.dll (beside winzee.dll) in
// %LOCALAPPDATA%\winzee\xaml\, named by the build's write time. Once loaded
// it stays (pinned) until ShellExperienceHost ends, its file locked: the
// build's own file must stay free for the next build. "" when it cannot be had.
std::wstring PreparedCopy()
{
    // Cut short (a path as long as the buffer) is as good as none: the folder
    // made from it is not winzee.dll's (the loader checks the same).
    wchar_t     self[MAX_PATH];
    const DWORD got = GetModuleFileNameW(g_hModule, self, MAX_PATH);
    if (!got || got >= MAX_PATH)
        return {};
    std::wstring source = self;
    source              = source.substr(0, source.find_last_of(L'\\') + 1) + L"winzee_xaml.dll";
    WIN32_FILE_ATTRIBUTE_DATA fa{};
    if (!GetFileAttributesExW(source.c_str(), GetFileExInfoStandard, &fa)) {
        Log(L"no %s", source.c_str());
        return {};
    }
    PWSTR local = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local)))
        return {};
    std::wstring dir = std::wstring(local) + L"\\winzee";
    CoTaskMemFree(local);
    CreateDirectoryW(dir.c_str(), nullptr);
    dir += L"\\xaml";
    CreateDirectoryW(dir.c_str(), nullptr);
    wchar_t name[64];
    swprintf_s(name, L"\\winzee_xaml-%08lX%08lX.dll", fa.ftLastWriteTime.dwHighDateTime,
               fa.ftLastWriteTime.dwLowDateTime);
    const std::wstring copy = dir + name;
    // There already, and whole: one cut short (Explorer ended while copying)
    // kept its name, and was attached -- and failed -- for as long as this
    // build was installed.
    WIN32_FILE_ATTRIBUTE_DATA had{};
    const bool whole = GetFileAttributesExW(copy.c_str(), GetFileExInfoStandard, &had) &&
                       had.nFileSizeLow == fa.nFileSizeLow && had.nFileSizeHigh == fa.nFileSizeHigh;
    // Copied under another name and renamed once whole: CopyFile gives the new
    // file its full size before its bytes, so one cut short passed the check
    // above all the same. (".tmp": not taken for an
    // earlier build's copy below, and written over by the next try.)
    if (!whole) {
        const std::wstring part = copy + L".tmp";
        if (!CopyFileW(source.c_str(), part.c_str(), FALSE) ||
            !MoveFileExW(part.c_str(), copy.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            Log(L"could not copy to %s (%lu)", copy.c_str(), GetLastError());
            DeleteFileW(part.c_str());
            return {};
        }
    }
    const DWORD acl = GrantAppPackages(copy);
    if (acl != ERROR_SUCCESS) {
        Log(L"could not let packaged apps load %s (%lu)", copy.c_str(), acl);
        return {};
    }
    // Earlier builds' copies: one was left per build, for good. Deleted now,
    // each that no ShellExperienceHost still has loaded (that one's delete
    // fails, and it goes at a later attach).
    {
        WIN32_FIND_DATAW fd{};
        // (".dll.tmp" too: an earlier build's copy that never got its name.)
        HANDLE           find = FindFirstFileW((dir + L"\\winzee_xaml-*.dll*").c_str(), &fd);
        if (find != INVALID_HANDLE_VALUE) {
            int removed = 0;
            do {
                const std::wstring other = dir + L"\\" + fd.cFileName;
                if (_wcsicmp(other.c_str(), copy.c_str()) != 0 && DeleteFileW(other.c_str()))
                    ++removed;
            } while (FindNextFileW(find, &fd));
            FindClose(find);
            if (removed)
                Log(L"%d copy(ies) of earlier builds removed", removed);
        }
    }
    return copy;
}

DWORD WINAPI AttachThread(void* param)
{
    const DWORD pid = static_cast<DWORD>(reinterpret_cast<UINT_PTR>(param));
    HRESULT     hr  = E_FAIL;
    const std::wstring dll = PreparedCopy();
    HMODULE wux = dll.empty() ? nullptr : LoadLibraryExW(L"Windows.UI.Xaml.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    auto    ixde = wux ? reinterpret_cast<decltype(&InitializeXamlDiagnosticsEx)>(
                          GetProcAddress(wux, "InitializeXamlDiagnosticsEx"))
                       : nullptr;
    if (ixde) {
        // Connection names tried from the first while "not found"; the
        // first was the one, in every test.
        for (int i = 1; i <= 100; ++i) {
            wchar_t connection[64];
            swprintf_s(connection, L"VisualDiagConnection%d", i);
            hr = ixde(connection, pid, L"", dll.c_str(), CLSID_WinzeeTap, nullptr);
            if (hr != HRESULT_FROM_WIN32(ERROR_NOT_FOUND))
                break;
        }
    }
    // `wux` is kept on purpose (one module reference per attach, a handful in
    // an Explorer's life): what InitializeXamlDiagnosticsEx leaves behind in
    // this process is not known, and a library let go under it would take
    // Explorer down.
    if (SUCCEEDED(hr)) {
        g_attached.store(pid);
        Log(L"winzee_xaml.dll attached to ShellExperienceHost %lu", pid);
    } else {
        // (One attach at a time, g_attaching: no other thread counts here.)
        const int failures = g_failed.load() == pid ? g_failures.load() + 1 : 1;
        g_failures.store(failures);
        g_failed.store(pid);
        Log(L"could not attach to ShellExperienceHost %lu: 0x%08X (%d of %d)", pid, hr, failures, kAttachTries);
    }
    g_attaching.store(0);
    return 0;
}

// Attached, or being attached, to `pid` (once per process).
void Attach(DWORD pid)
{
    if (!pid || pid == g_attached.load() || (pid == g_failed.load() && g_failures.load() >= kAttachTries))
        return;
    DWORD expected = 0;
    if (!g_attaching.compare_exchange_strong(expected, pid))
        return;   // one at a time
    if (HANDLE t = CreateThread(nullptr, 0, &AttachThread, reinterpret_cast<void*>(static_cast<UINT_PTR>(pid)), 0,
                                nullptr))
        CloseHandle(t);
    else
        g_attaching.store(0);
}

} // namespace

bool Wanted()
{
    return g_windowsCalendar.load() && location::FlyoutsAtTop();
}

bool WindowsCalendar()
{
    return g_windowsCalendar.load();
}

void SetWindowsCalendar(bool windows)
{
    g_windowsCalendar.store(windows);
    Update();
}

bool ShouldMirror(DWORD pid)
{
    if (!Wanted())
        return false;
    if (pid == g_attached.load())
        return true;
    Attach(pid);   // its regions mirrored once it is in
    return false;
}

void Update()
{
    if (Wanted())
        Attach(FindShellExperienceHost());
}

} // namespace winzee::notification_center
