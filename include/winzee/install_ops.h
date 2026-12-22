// What installing and removing winzee does around Explorer, shared by
// winzee_install.exe (the command-line tool, src/install) and winzee_setup.exe
// (the installer window, setup\):
//
//   UseShellUsersHive()   HKCU = the desktop user's hive, when elevated as another account
//   DesktopUserLocalAppData()  that user's %LOCALAPPDATA%
//   DesktopUserToken()    that user's rights, to act in their folders with
//   QuitShell()           ask winzee_shell.exe to end cleanly, and wait for it
//   StartExplorerUnelevated()  Explorer started as the desktop user, not elevated
//   EndHolders()          end, through the Restart Manager, what holds given files
//   EndXamlHosts()        let go of winzee_xaml.dll (the Notification Center's
//                         process); EndShellExperienceHost() without the
//                         Restart Manager
//   ExitExplorer()        Explorer's own "Exit Explorer", terminated if it stays
//   RestartExplorer()     end the shell's Explorer and have it back, not elevated
//
// Header-only, as the other shared headers: winzee_setup is built by DIL's
// toolchain (clang), winzee_install by CMake's (MSVC).
#pragma once

#include "winzee/common.h"
#include "winzee/ipc.h"
#include <restartmanager.h>
#include <sddl.h>
#include <shlobj.h>
#include <tlhelp32.h>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace wz {
namespace install {

// Where a step says what it did (a console line, a line in the setup window).
using Say = std::function<void(const std::wstring&)>;

// The user a process runs as (its token's SID); empty when it cannot be read.
inline std::unique_ptr<BYTE[]> TokenUserOf(HANDLE process)
{
    HANDLE token = nullptr;
    if (!OpenProcessToken(process, TOKEN_QUERY, &token))
        return nullptr;
    DWORD size = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &size);
    std::unique_ptr<BYTE[]> buf;
    if (size) {
        buf.reset(new BYTE[size]);
        if (!GetTokenInformation(token, TokenUser, buf.get(), size, &size))
            buf.reset();
    }
    CloseHandle(token);
    return buf;
}

// The process of the desktop's shell (Explorer): its desktop window's, else
// its taskbar's. 0 when there is no shell.
inline DWORD ShellPid()
{
    HWND shell = GetShellWindow();
    if (!shell)
        shell = FindWindowW(L"Shell_TrayWnd", nullptr);
    DWORD pid = 0;
    if (shell)
        GetWindowThreadProcessId(shell, &pid);
    return pid;
}

// winzee's per-user values (HKCU\Software\Winzee: ShellPath, BootCount,
// Disabled, TaskbarPrevState) belong to the user whose Explorer winzee.dll
// runs in. Elevated with another account's credentials (a standard user
// approving as an admin), this process's HKCU is that admin's: the shell path
// went there and winzee.dll never found it. So HKCU is pointed at the shell
// user's own hive (HKEY_USERS\<sid>) whenever the two differ. For the whole
// process (RegOverridePredefKey): call it once, first.
inline void UseShellUsersHive(const Say& say)
{
    const DWORD pid = ShellPid();
    HANDLE proc = pid ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid) : nullptr;
    if (!proc)
        return;
    auto theirs = TokenUserOf(proc);
    CloseHandle(proc);
    auto mine = TokenUserOf(GetCurrentProcess());
    if (!theirs || !mine)
        return;
    PSID them = reinterpret_cast<TOKEN_USER*>(theirs.get())->User.Sid;
    if (EqualSid(them, reinterpret_cast<TOKEN_USER*>(mine.get())->User.Sid))
        return;   // the same user: HKCU is theirs already

    LPWSTR sid = nullptr;
    if (!ConvertSidToStringSidW(them, &sid))
        return;
    HKEY hive = nullptr;
    if (RegOpenKeyExW(HKEY_USERS, sid, 0, KEY_READ | KEY_WRITE, &hive) == ERROR_SUCCESS &&
        RegOverridePredefKey(HKEY_CURRENT_USER, hive) == ERROR_SUCCESS) {
        // `hive` stays open for the life of the process: HKCU is it now.
        say(std::wstring(L"Per-user settings go to the desktop user's hive (") + sid + L").");
    } else {
        say(std::wstring(L"Could not open the desktop user's hive (") + sid +
            L"): per-user settings go to this account's.");
        if (hive)
            RegCloseKey(hive);
    }
    LocalFree(sid);
}

// The desktop user's %LOCALAPPDATA% (winzee.db, shell.log, the xaml copies):
// from their Explorer's token, else from their hive's Volatile Environment
// (HKCU, after UseShellUsersHive), else this process's own. "" when none.
inline std::wstring DesktopUserLocalAppData()
{
    std::wstring out;
    const DWORD pid = ShellPid();
    if (HANDLE proc = pid ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid) : nullptr) {
        HANDLE token = nullptr;
        if (OpenProcessToken(proc, TOKEN_QUERY | TOKEN_IMPERSONATE | TOKEN_DUPLICATE, &token)) {
            PWSTR p = nullptr;
            if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, token, &p)))
                out = p;
            CoTaskMemFree(p);
            CloseHandle(token);
        }
        CloseHandle(proc);
    }
    if (out.empty()) {
        wchar_t buf[MAX_PATH * 2];
        DWORD   size = sizeof buf;
        if (RegGetValueW(HKEY_CURRENT_USER, L"Volatile Environment", L"LOCALAPPDATA", RRF_RT_REG_SZ, nullptr, buf,
                         &size) == ERROR_SUCCESS)
            out = buf;
    }
    if (out.empty()) {
        PWSTR p = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &p)))
            out = p;
        CoTaskMemFree(p);
    }
    return out;
}

// The desktop user's own rights, as an impersonation token from their
// Explorer's, for what an elevated installer does inside their folders
// (%LOCALAPPDATA%\winzee): the user can make links there, and followed with
// an administrator's rights a link could have them delete any folder -- with
// their own, only what they could delete themselves. Null when there is no
// Explorer or its token cannot be had. The caller closes it. Take it before
// restarting Explorer: the token outlives its process.
inline HANDLE DesktopUserToken()
{
    HANDLE      out = nullptr;
    const DWORD pid = ShellPid();
    if (HANDLE proc = pid ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid) : nullptr) {
        HANDLE token = nullptr;
        if (OpenProcessToken(proc, TOKEN_DUPLICATE | TOKEN_QUERY, &token)) {
            if (!DuplicateTokenEx(token, TOKEN_IMPERSONATE | TOKEN_QUERY, nullptr, SecurityImpersonation,
                                  TokenImpersonation, &out))
                out = nullptr;
            CloseHandle(token);
        }
        CloseHandle(proc);
    }
    return out;
}

// Asks a running winzee_shell to end cleanly (its bars give their strip back,
// and it says Bye, so winzee.dll does not start it again) and waits a little
// for it. True when one was asked.
inline bool QuitShell()
{
    HWND  link = FindWindowExW(HWND_MESSAGE, nullptr, kIpcShellClass, nullptr);
    DWORD pid  = 0;
    if (link)
        GetWindowThreadProcessId(link, &pid);
    HANDLE ev   = OpenEventW(EVENT_MODIFY_STATE, FALSE, kShellQuitEvent);
    HANDLE proc = ev && pid ? OpenProcess(SYNCHRONIZE, FALSE, pid) : nullptr;
    // Elevated with another account's credentials (as UseShellUsersHive): the
    // event and the shell's process have the shell user's default security,
    // which grants that account nothing -- the shell was never asked to end,
    // and an upgrade left it running from the files moved aside. Both asked for again
    // as the desktop user.
    if (!ev && GetLastError() == ERROR_ACCESS_DENIED) {
        if (HANDLE user = DesktopUserToken()) {
            if (SetThreadToken(nullptr, user)) {
                ev   = OpenEventW(EVENT_MODIFY_STATE, FALSE, kShellQuitEvent);
                proc = ev && pid ? OpenProcess(SYNCHRONIZE, FALSE, pid) : nullptr;
                RevertToSelf();
            }
            CloseHandle(user);
        }
    }
    if (!ev) {
        if (proc)
            CloseHandle(proc);
        return false;
    }
    SetEvent(ev);
    CloseHandle(ev);
    if (proc) {
        WaitForSingleObject(proc, 5000);
        CloseHandle(proc);
    }
    return true;
}

// A process of the desktop user's, not elevated, in this session: sihost.exe
// (the Shell Infrastructure Host, always there while the user is signed in).
inline DWORD UserShellHostPid()
{
    DWORD session = 0;
    ProcessIdToSessionId(GetCurrentProcessId(), &session);
    DWORD found = 0;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE)
        return 0;
    PROCESSENTRY32W pe = { sizeof pe };
    for (BOOL ok = Process32FirstW(snap, &pe); ok && !found; ok = Process32NextW(snap, &pe)) {
        DWORD s = 0;
        if (_wcsicmp(pe.szExeFile, L"sihost.exe") == 0 && ProcessIdToSessionId(pe.th32ProcessID, &s) && s == session)
            found = pe.th32ProcessID;
    }
    CloseHandle(snap);
    return found;
}

// Starts Explorer as the desktop user's shell, NOT elevated, though this
// process is: as a child of the user's sihost.exe (PROC_THREAD_ATTRIBUTE_PARENT_PROCESS),
// whose token it inherits. Started from here as is, Explorer ran as
// administrator. False when it could not (the caller says what to do).
inline bool StartExplorerUnelevated()
{
    const DWORD parentPid = UserShellHostPid();
    HANDLE parent = parentPid ? OpenProcess(PROCESS_CREATE_PROCESS, FALSE, parentPid) : nullptr;
    if (!parent)
        return false;
    SIZE_T size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
    auto list = static_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(HeapAlloc(GetProcessHeap(), 0, size));
    bool started = false;
    if (list && InitializeProcThreadAttributeList(list, 1, 0, &size)) {
        wchar_t    explorer[MAX_PATH] = {};
        const UINT n = GetWindowsDirectoryW(explorer, MAX_PATH);
        // The Windows folder's own explorer.exe, or nothing: with no folder
        // read, "\explorer.exe" would be looked for at the drive's root.
        if (n && n < MAX_PATH - 14 &&
            UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_PARENT_PROCESS, &parent, sizeof parent, nullptr,
                                      nullptr)) {
            wcscat_s(explorer, L"\\explorer.exe");
            STARTUPINFOEXW si = {};
            si.StartupInfo.cb  = sizeof si;
            si.lpAttributeList = list;
            PROCESS_INFORMATION pi = {};
            started = CreateProcessW(explorer, nullptr, nullptr, nullptr, FALSE, EXTENDED_STARTUPINFO_PRESENT,
                                     nullptr, nullptr, &si.StartupInfo, &pi) != FALSE;
            if (pi.hProcess) CloseHandle(pi.hProcess);
            if (pi.hThread)  CloseHandle(pi.hThread);
        }
        DeleteProcThreadAttributeList(list);   // whenever it was initialized
    }
    if (list)
        HeapFree(GetProcessHeap(), 0, list);
    CloseHandle(parent);
    return started;
}

// ---- Windows' Restart Manager (rstrtmgr.dll, loaded when first needed: both
// builds of this header link nothing more for it).
namespace detail {
struct RmApi
{
    decltype(&RmStartSession)      start    = nullptr;
    decltype(&RmRegisterResources) reg      = nullptr;
    decltype(&RmGetList)           list     = nullptr;
    decltype(&RmShutdown)          shutdown = nullptr;
    decltype(&RmEndSession)        end      = nullptr;
    bool                           ok       = false;
};
inline const RmApi& Rm()
{
    static const RmApi api = [] {
        RmApi a;
        HMODULE m = LoadLibraryExW(L"rstrtmgr.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!m)
            return a;
        a.start    = reinterpret_cast<decltype(&RmStartSession)>(GetProcAddress(m, "RmStartSession"));
        a.reg      = reinterpret_cast<decltype(&RmRegisterResources)>(GetProcAddress(m, "RmRegisterResources"));
        a.list     = reinterpret_cast<decltype(&RmGetList)>(GetProcAddress(m, "RmGetList"));
        a.shutdown = reinterpret_cast<decltype(&RmShutdown)>(GetProcAddress(m, "RmShutdown"));
        a.end      = reinterpret_cast<decltype(&RmEndSession)>(GetProcAddress(m, "RmEndSession"));
        a.ok       = a.start && a.reg && a.list && a.shutdown && a.end;
        return a;
    }();
    return api;
}
} // namespace detail

// Ends, through Windows' Restart Manager, every process that has one of
// `files` open or mapped, and the processes `pids`: each named in the log,
// asked to close as at a sign-out first, ended only if it does not. Not
// restarted here (RmRestart would start Explorer with this elevated process's
// rights): the caller brings back what it needs. The number of processes
// there were to end; -1 when the Restart Manager could not be used (the
// caller ends them its own way).
//
// It was: Explorer terminated, and every ShellExperienceHost of the session
// with it, whatever held the files; now exactly the processes Windows says
// hold them, each given the chance to close.
inline int EndHolders(const std::vector<std::wstring>& files, const std::vector<DWORD>& pids, const Say& say)
{
    const detail::RmApi& rm = detail::Rm();
    if (!rm.ok)
        return -1;
    DWORD   session = 0;
    wchar_t key[CCH_RM_SESSION_KEY + 1] = {};
    if (rm.start(&session, 0, key) != ERROR_SUCCESS)
        return -1;
    std::vector<LPCWSTR> names;
    for (const auto& f : files)
        names.push_back(f.c_str());
    // A process by its id and start time (a reused id is another process).
    std::vector<RM_UNIQUE_PROCESS> procs;
    for (DWORD pid : pids) {
        HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (!p)
            continue;
        FILETIME created{}, exited{}, kernel{}, user{};
        if (GetProcessTimes(p, &created, &exited, &kernel, &user))
            procs.push_back(RM_UNIQUE_PROCESS{ pid, created });
        CloseHandle(p);
    }
    int ended = -1;
    if (rm.reg(session, (UINT)names.size(), names.empty() ? nullptr : names.data(), (UINT)procs.size(),
               procs.empty() ? nullptr : procs.data(), 0, nullptr) == ERROR_SUCCESS) {
        UINT                         needed = 0, count = 0;
        DWORD                        reasons = 0;
        std::vector<RM_PROCESS_INFO> info;
        DWORD                        r = rm.list(session, &needed, &count, nullptr, &reasons);
        // Asked again while the list outgrows the room made for it (another
        // holder started between two calls): once was not always enough, and
        // the whole Restart Manager was then given up for the caller's own way.
        for (int tries = 0; r == ERROR_MORE_DATA && needed && tries < 5; ++tries) {
            info.resize(needed + 4);
            count = (UINT)info.size();
            r     = rm.list(session, &needed, &count, info.data(), &reasons);
        }
        if (r == ERROR_SUCCESS) {
            info.resize(count);
            for (const auto& i : info)
                say(std::wstring(L"Closing ") + i.strAppName + L" (pid " + std::to_wstring(i.Process.dwProcessId) +
                    L").");
            ended = (int)count;
            if (count && rm.shutdown(session, 0, nullptr) != ERROR_SUCCESS) {
                say(L"Not everything closed when asked: ended.");
                if (rm.shutdown(session, RmForceShutdown, nullptr) != ERROR_SUCCESS) {
                    say(L"The Restart Manager could not end them all.");
                    ended = -1;   // the caller's own way, for what is left
                }
            }
        }
    }
    rm.end(session);
    return ended;
}

// Ends this session's ShellExperienceHost (the Notification Center's
// process): winzee.dll attaches winzee_xaml.dll to it, which stays there,
// pinned, changing its layout, until the process ends -- an Explorer restart
// does not take it out. Windows starts it again when it is next wanted
// (Win+N). The number of processes ended.
inline int EndShellExperienceHost()
{
    DWORD session = 0;
    ProcessIdToSessionId(GetCurrentProcessId(), &session);
    int ended = 0;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE)
        return 0;
    PROCESSENTRY32W pe = { sizeof pe };
    for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe)) {
        DWORD s = 0;
        if (_wcsicmp(pe.szExeFile, L"ShellExperienceHost.exe") != 0 ||
            !ProcessIdToSessionId(pe.th32ProcessID, &s) || s != session)
            continue;
        if (HANDLE p = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pe.th32ProcessID)) {
            if (TerminateProcess(p, 0)) {
                WaitForSingleObject(p, 5000);
                ++ended;
            }
            CloseHandle(p);
        }
    }
    CloseHandle(snap);
    return ended;
}

// winzee_xaml.dll's way out: the processes that hold its copies (the desktop
// user's %LOCALAPPDATA%\winzee\xaml, notification_center.cpp PreparedCopy)
// ended through the Restart Manager -- none when no copy is loaded. Without
// it (or no folder to look in): every ShellExperienceHost of the session, as
// before. The number of processes ended.
inline int EndXamlHosts(const Say& say)
{
    const std::wstring local = DesktopUserLocalAppData();
    if (local.empty())
        return EndShellExperienceHost();
    const std::wstring        dir = local + L"\\winzee\\xaml";
    std::vector<std::wstring> files;
    WIN32_FIND_DATAW          fd{};
    HANDLE                    find = FindFirstFileW((dir + L"\\winzee_xaml-*.dll").c_str(), &fd);
    if (find != INVALID_HANDLE_VALUE) {
        do
            files.push_back(dir + L"\\" + fd.cFileName);
        while (FindNextFileW(find, &fd));
        FindClose(find);
    }
    if (files.empty())
        return 0;   // never attached: nothing holds it
    const int n = EndHolders(files, {}, say);
    return n >= 0 ? n : EndShellExperienceHost();
}

// Waits up to `ms` for a shell (Explorer's desktop window) to be there.
inline bool WaitForShell(DWORD ms)
{
    for (DWORD waited = 0; waited < ms; waited += 250) {
        if (GetShellWindow())
            return true;
        Sleep(250);
    }
    return GetShellWindow() != nullptr;
}

// Explorer's own "Exit Explorer" (Ctrl+Shift+right click on the taskbar):
// 0x5B4 (WM_USER + 436) posted to the process's Shell_TrayWnd. It closes
// cleanly in about a second, and Windows does not start it again by itself.
// Not ended within `ms`, the process is terminated: an Explorer that had
// taken down its taskbar and desktop but stayed alive (its main thread still
// pumping) left the next Explorer's taskbar hung in the immersive shell
// service, waiting on it, with no bar at all. How it went:
// NotTried (no such process, or no taskbar of its own to ask), Exited (it
// closed when asked), Terminated (ended by force -- which Winlogon answers by
// starting a shell itself), Failed (asked, and still there).
enum class ExitResult { NotTried, Exited, Terminated, Failed };

inline ExitResult ExitExplorer(DWORD pid, DWORD ms, const Say& say)
{
    HANDLE proc = OpenProcess(SYNCHRONIZE | PROCESS_TERMINATE, FALSE, pid);
    if (!proc)
        return ExitResult::NotTried;
    // The taskbar of that process (winzee hides it, but it is there).
    HWND tray = nullptr;
    for (HWND w = FindWindowExW(nullptr, nullptr, L"Shell_TrayWnd", nullptr); w;
         w = FindWindowExW(nullptr, w, L"Shell_TrayWnd", nullptr)) {
        DWORD owner = 0;
        GetWindowThreadProcessId(w, &owner);
        if (owner == pid) {
            tray = w;
            break;
        }
    }
    ExitResult result = ExitResult::NotTried;
    if (tray) {
        if (PostMessageW(tray, WM_USER + 436, 0, 0) && WaitForSingleObject(proc, ms) == WAIT_OBJECT_0) {
            result = ExitResult::Exited;
        } else {
            say(L"Explorer did not finish exiting: ended.");
            result = TerminateProcess(proc, 0) && WaitForSingleObject(proc, 10000) == WAIT_OBJECT_0
                         ? ExitResult::Terminated
                         : ExitResult::Failed;
        }
    }
    CloseHandle(proc);
    return result;
}

// Ends the shell's Explorer -- which unloads winzee's DLLs from it, freeing
// their files -- and has it back: Windows restarts it itself, else it is
// started here, as the desktop user. True when a shell is there again.
// `files`: winzee's files Explorer may hold (old ones moved aside): whatever
// else holds them is ended with it.
//
// First Explorer's own Exit Explorer (ExitExplorer), then -- for whatever
// else holds the files, or an Explorer that did not go -- the Restart Manager
// (EndHolders), which asks before it ends; without it, Explorer is terminated
// as before. The Restart Manager alone asked Explorer as a sign-out does, and
// one Explorer that would not close took its 30 s twice, then was ended by
// force: a minute and a half without a bar.
inline bool RestartExplorer(const Say& say, const std::vector<std::wstring>& files = {})
{
    const DWORD      shellPid = ShellPid();
    const ExitResult exited   = shellPid && GetShellWindow() ? ExitExplorer(shellPid, 5000, say) : ExitResult::NotTried;
    if (exited == ExitResult::Exited || exited == ExitResult::Terminated) {
        if (exited == ExitResult::Exited)
            say(L"Explorer exited.");
        // The files' other holders, asked to close in turn (none: nothing to do).
        if (!files.empty())
            EndHolders(files, {}, say);
        // A clean exit is not restarted by Windows: started here, unless one
        // came up meanwhile. One ended by force is restarted by Winlogon:
        // given the time it takes, as below -- started here after 2 s as
        // well, the two Explorers raced to be the shell.
        if (WaitForShell(exited == ExitResult::Terminated ? 5000 : 2000))
            return true;
    } else if (shellPid && (GetShellWindow() || exited == ExitResult::Failed) &&
               EndHolders(files, { shellPid }, say) >= 0) {
        // (Failed: asked to exit, its desktop may be gone already -- but the
        // process is still there, and is ended here before another starts.)
        // Ended; Windows usually starts its shell again by itself.
        if (WaitForShell(5000))
            return true;
    } else if (HWND shell = GetShellWindow()) {
        // Terminate the shell Explorer process, when there is one (an
        // Explorer killed earlier and not restarted by Windows: none -- it is
        // only started). WM_QUIT to Shell_TrayWnd is unreliable on Windows
        // 11, so it is terminated directly.
        DWORD pid = 0;
        GetWindowThreadProcessId(shell, &pid);
        HANDLE hProc = pid ? OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pid) : nullptr;
        if (hProc) {
            TerminateProcess(hProc, 0);
            WaitForSingleObject(hProc, 10000);
            CloseHandle(hProc);
        }
        // Windows usually restarts the shell itself (Winlogon) when it dies.
        if (WaitForShell(5000))
            return true;
    }

    // Not there (an Explorer killed from outside was not
    // restarted, and --install reported success with no Explorer at all).
    if (StartExplorerUnelevated() && WaitForShell(15000)) {
        say(L"Started Explorer.");
        return true;
    }
    say(L"Explorer is not running and could not be started: start it from Task Manager "
        L"(Run new task: explorer, without administrative privileges).");
    return false;
}

} // namespace install
} // namespace wz
