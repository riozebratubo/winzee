// winzee_install.exe — Registers/unregisters winzee's COM server (a drive
// folder extension, registry.h), then optionally restarts Explorer.
//
//   winzee_install --install     Register and restart Explorer
//   winzee_install --uninstall   Unregister and restart Explorer
//   winzee_install --register    Register only (no restart)
//   winzee_install --unregister  Unregister only (no restart)
//   winzee_install --restore-taskbar
//                                Put the Windows taskbar's auto-hide state back
//                                (what winzee changed to release its work area)
//   winzee_install --quit-shell  Ask winzee_shell.exe to end cleanly
//   winzee_install --toggle-apps Open (or close) the apps menu, as the Win key does
//   winzee_install --settings    Open winzee's settings window
//   winzee_install --reset-guard Let winzee load again after the crash guard
//                                kept it out of Explorer
//
// --install / --register also record winzee_shell.exe's path (given as the
// next argument, or found beside this exe or in build-all's output) for
// winzee.dll to start.
//
// winzee_setup.exe (setup\) is the installer for an end user: it copies winzee
// to Program Files and does the same registration. This tool registers winzee
// where it was built, for development (install.bat, rebuild.bat).

#include "winzee/common.h"
#include "winzee/install_ops.h"
#include "winzee/ipc.h"
#include "winzee/registry.h"
#include "winzee/taskbar_location.h"
#include "winzee/taskbar_state.h"
#include <cstdio>
#include <memory>
#include <string>

// winzee_shell.exe for winzee.dll to start (HKCU\Software\Winzee\ShellPath):
// `given` when there is one, else beside this exe, else where build-all puts
// it (build\shell\winzee_shell-win64[-debug]\, this exe being in
// build\x64-<config>\bin). Empty when none is found.
static std::wstring FindShell(const std::wstring& exeDir, const std::wstring& given)
{
    std::wstring tries[] = {
        given,
        exeDir + L"winzee_shell.exe",
        exeDir + L"..\\..\\shell\\winzee_shell-win64-debug\\winzee_shell.exe",
        exeDir + L"..\\..\\shell\\winzee_shell-win64\\winzee_shell.exe",
    };
    for (const auto& t : tries) {
        if (t.empty())
            continue;
        // Longer than the buffer, the call says how much room it needs and
        // writes nothing: `full` was read all the same, unset.
        wchar_t     full[MAX_PATH * 2] = {};
        const DWORD got                = GetFullPathNameW(t.c_str(), _countof(full), full, nullptr);
        if (!got || got >= _countof(full))
            continue;
        DWORD attrs = GetFileAttributesW(full);
        if (attrs != INVALID_FILE_ATTRIBUTES && !(attrs & FILE_ATTRIBUTE_DIRECTORY))
            return full;
    }
    return {};
}

static void Say(const std::wstring& line) { wprintf(L"%s\n", line.c_str()); }

using wz::install::QuitShell;

int wmain(int argc, wchar_t* argv[])
{
    if (argc < 2) {
        wprintf(L"Usage: winzee_install [--install [shell.exe]|--uninstall|--register [shell.exe]|--unregister|"
                L"--restore-taskbar|--quit-shell|--toggle-apps|--settings|--reset-guard]\n");
        return 1;
    }

    std::wstring cmd = argv[1];

    // Before anything reads or writes HKCU\Software\Winzee.
    wz::install::UseShellUsersHive(Say);

    if (cmd == L"--reset-guard") {
        // The crash guard (winzee_loader.dll): past kCrashGuardLimit Explorer
        // starts that ended within kStableAfterMs, winzee stays out of
        // Explorer until this count goes back to 0. Said, then cleared; the
        // next Explorer start loads winzee again.
        const DWORD boots = wz::ReadRegDword(wz::kRegBootCount, 0);
        if (boots >= wz::kCrashGuardLimit)
            wprintf(L"The crash guard had stopped winzee (%lu short Explorer starts in a row).\n", boots);
        else
            wprintf(L"The crash guard had not stopped winzee (%lu of %lu short starts).\n", boots,
                    wz::kCrashGuardLimit);
        wz::WriteRegDword(wz::kRegBootCount, 0);
        wprintf(L"Cleared: winzee loads at the next Explorer start.\n");
        return 0;
    }

    if (cmd == L"--restore-taskbar") {
        wprintf(wz::RestoreTaskbarState() ? L"Taskbar auto-hide state restored.\n"
                                          : L"No auto-hide state to restore.\n");
        wprintf(wz::RestoreTaskbarLocation() ? L"Taskbar location restored.\n"
                                             : L"No taskbar location to restore.\n");
        return 0;
    }
    if (cmd == L"--toggle-apps") {
        // What the Win key does (winzee.dll), for a test or a hotkey of one's
        // own: the apps menu, on the monitor under the mouse.
        HWND link = FindWindowExW(HWND_MESSAGE, nullptr, wz::kIpcShellClass, nullptr);
        if (!link) {
            wprintf(L"winzee_shell is not running.\n");
            return 1;
        }
        DWORD pid = 0;
        GetWindowThreadProcessId(link, &pid);
        AllowSetForegroundWindow(pid);
        POINT pt{};
        GetCursorPos(&pt);
        wz::IpcShowApps s;
        s.x = pt.x;
        s.y = pt.y;
        return wz::IpcSend(link, nullptr, wz::IpcKind::ShowApps, 0, &s, sizeof s) ? 0 : 1;
    }
    if (cmd == L"--settings") {
        HWND link = FindWindowExW(HWND_MESSAGE, nullptr, wz::kIpcShellClass, nullptr);
        if (!link) {
            wprintf(L"winzee_shell is not running.\n");
            return 1;
        }
        DWORD pid = 0;
        GetWindowThreadProcessId(link, &pid);
        AllowSetForegroundWindow(pid);
        return wz::IpcSend(link, nullptr, wz::IpcKind::ShowSettings, 0, nullptr, 0) ? 0 : 1;
    }
    if (cmd == L"--quit-shell") {
        wprintf(QuitShell() ? L"Asked winzee_shell to end.\n" : L"winzee_shell is not running.\n");
        return 0;
    }
    bool do_install   = (cmd == L"--install" || cmd == L"--register");
    bool do_restart   = (cmd == L"--install" || cmd == L"--uninstall");
    // Anything else used to fall through to the unregister branch: a typo
    // (--instal) or --help ended the shell, unregistered winzee and, for
    // nothing it named, left Explorer to come back without it.
    if (!do_install && cmd != L"--uninstall" && cmd != L"--unregister") {
        wprintf(L"Unknown command: %s (run without arguments for the list).\n", cmd.c_str());
        return 1;
    }

    if (do_install) {
        // Build the loader DLL path: same directory as this exe.
        wchar_t     exe_path[MAX_PATH] = {};
        const DWORD got = GetModuleFileNameW(nullptr, exe_path, MAX_PATH);
        wchar_t*    sep = got && got < MAX_PATH ? wcsrchr(exe_path, L'\\') : nullptr;
        if (!sep) {
            // Cut short (a path past MAX_PATH) or not read: a loader path
            // made from it would register a file that is not there.
            wprintf(L"Could not read this program's own path: nothing registered.\n");
            return 1;
        }
        *(sep + 1) = L'\0';

        std::wstring loader_path = exe_path;
        loader_path += wz::kLoaderDll;

        HRESULT hr = winzee::Register(loader_path);
        if (FAILED(hr)) {
            wprintf(L"Registration failed (0x%08X). Run as administrator.\n", hr);
            return 1;
        }
        // A drive folder extension (registry.h), not a ShellServiceObject:
        // the message named the mechanism winzee left early on.
        wprintf(L"Registered winzee's COM server as a drive folder extension.\n");

        // --install <shell.exe>: the shell to start; else found by FindShell.
        std::wstring shell = FindShell(exe_path, argc > 2 ? argv[2] : L"");
        if (shell.empty()) {
            wprintf(L"winzee_shell.exe not found: Winzee stays out of Explorer for this user (build it, or pass its path; or set LaunchShell to 0 to run a shell by hand).\n");
        } else {
            // Said when it could not be written (as winzee_setup does):
            // winzee.dll then starts no shell, with nothing to tell why.
            const LSTATUS wrote = RegSetKeyValueW(HKEY_CURRENT_USER, wz::kRegRoot, wz::kRegShellPath, REG_SZ,
                                                  shell.c_str(),
                                                  static_cast<DWORD>((shell.size() + 1) * sizeof(wchar_t)));
            if (wrote == ERROR_SUCCESS)
                wprintf(L"Shell: %s\n", shell.c_str());
            else
                wprintf(L"Could not record the shell's path (error %ld): Winzee stays out of Explorer for this user.\n", wrote);
        }
    } else {
        // The shell first, while Windows' taskbar is still hidden: its bars
        // give their strip back, and it says Bye, which shows that taskbar.
        if (QuitShell())
            wprintf(L"Ended winzee_shell.\n");

        // Undo the auto-hide winzee set, while the old Explorer still runs, so
        // the restarted one comes back with the user's own setting.
        if (wz::RestoreTaskbarState())
            wprintf(L"Restored the taskbar's auto-hide state.\n");
        // The location winzee set for Windows' flyouts (its bar's edge).
        if (wz::RestoreTaskbarLocation())
            wprintf(L"Restored the taskbar's location.\n");

        HRESULT hr = winzee::Unregister();
        if (FAILED(hr)) {
            wprintf(L"Unregistration failed (0x%08X). Run as administrator.\n", hr);
            return 1;
        }
        wprintf(L"Unregistered winzee.\n");
    }

    if (do_restart) {
        // The Notification Center's process, which holds winzee_xaml.dll until
        // it ends (an Explorer restart does not take it out): as Winzee Setup
        // does. Left running, an uninstall kept its layout changed, and a new
        // build's copy was attached beside the old one's.
        if (wz::install::EndXamlHosts(Say) > 0)
            wprintf(L"Restarted the Notification Center's process (it held winzee_xaml.dll).\n");
        wprintf(L"Restarting Explorer...\n");
        // (Not back: RestartExplorer has said so, and how to start it. "Done"
        // was said after that all the same. The registration itself stands.)
        if (wz::install::RestartExplorer(Say))
            wprintf(L"Done.\n");
    }

    return 0;
}
