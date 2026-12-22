#pragma once

#include "winzee/common.h"
#include <shlobj.h>
#include <string>

namespace winzee {

// Register the loader DLL as a COM InProcServer32 and as a Drive FolderExtension
// so Explorer loads it early during shell startup. `loader_path` is the full
// path to winzee_loader.dll.
inline HRESULT Register(const std::wstring& loader_path)
{
    HKEY key = nullptr;
    LSTATUS ls;

    // HKLM\SOFTWARE\Classes\CLSID\{...}\InProcServer32
    std::wstring clsid_key = L"SOFTWARE\\Classes\\CLSID\\";
    clsid_key += wz::kClsidStr;

    std::wstring inproc_key = clsid_key + L"\\InProcServer32";
    ls = RegCreateKeyExW(HKEY_LOCAL_MACHINE, inproc_key.c_str(), 0, nullptr,
                         0, KEY_WRITE, nullptr, &key, nullptr);
    if (ls != ERROR_SUCCESS) return HRESULT_FROM_WIN32(ls);

    ls = RegSetValueExW(key, nullptr, 0, REG_SZ,
                        reinterpret_cast<const BYTE*>(loader_path.c_str()),
                        static_cast<DWORD>((loader_path.size() + 1) * sizeof(wchar_t)));
    // ThreadingModel = Apartment, in the same key (it was opened a second
    // time for this, and a failure went unsaid: COM then takes the loader for
    // a main-thread-only server).
    if (ls == ERROR_SUCCESS) {
        const wchar_t model[] = L"Apartment";
        ls = RegSetValueExW(key, L"ThreadingModel", 0, REG_SZ,
                            reinterpret_cast<const BYTE*>(model), sizeof(model));
    }
    RegCloseKey(key);
    if (ls != ERROR_SUCCESS) return HRESULT_FROM_WIN32(ls);

    // Drive\shellex\FolderExtensions\{CLSID} — Explorer enumerates every
    // drive's folder extensions during shell startup, which triggers
    // CoCreateInstance on our CLSID.
    std::wstring fe_key = L"SOFTWARE\\Classes\\Drive\\shellex\\FolderExtensions\\";
    fe_key += wz::kClsidStr;

    ls = RegCreateKeyExW(HKEY_LOCAL_MACHINE, fe_key.c_str(), 0, nullptr,
                         0, KEY_WRITE, nullptr, &key, nullptr);
    if (ls != ERROR_SUCCESS) return HRESULT_FROM_WIN32(ls);

    const wchar_t desc[] = L"Winzee Taskbar";
    RegSetValueExW(key, nullptr, 0, REG_SZ,
                   reinterpret_cast<const BYTE*>(desc), sizeof(desc));

    // DriveMask = 0xFF — all drives. Part of the registration: one that
    // could not be written is said, not passed over.
    DWORD mask = 0xFF;
    ls = RegSetValueExW(key, L"DriveMask", 0, REG_DWORD,
                        reinterpret_cast<const BYTE*>(&mask), sizeof(mask));
    RegCloseKey(key);
    if (ls != ERROR_SUCCESS) return HRESULT_FROM_WIN32(ls);

    // Also remove any stale ShellServiceObject entry from earlier attempts.
    std::wstring sso_key =
        L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Explorer\\ShellServiceObjects\\";
    sso_key += wz::kClsidStr;
    RegDeleteKeyW(HKEY_LOCAL_MACHINE, sso_key.c_str());

    // Reset crash guard so a fresh install starts clean.
    wz::WriteRegDword(wz::kRegBootCount, 0);
    wz::WriteRegDword(wz::kRegDisabled, 0);

    return S_OK;
}

// Remove all registry entries. A key that is not there is no failure; the
// first one that is there and could not be removed is (not elevated: access
// denied). It answered S_OK whatever happened, and an uninstall that removed
// nothing said "Unregistered" and restarted Explorer with winzee still in it.
// Every key is tried all the same.
inline HRESULT Unregister()
{
    HRESULT result = S_OK;
    auto remove = [&result](const std::wstring& key) {
        const LSTATUS ls = RegDeleteKeyW(HKEY_LOCAL_MACHINE, key.c_str());
        if (ls != ERROR_SUCCESS && ls != ERROR_FILE_NOT_FOUND && ls != ERROR_PATH_NOT_FOUND && SUCCEEDED(result))
            result = HRESULT_FROM_WIN32(ls);
    };

    std::wstring clsid_key = L"SOFTWARE\\Classes\\CLSID\\";
    clsid_key += wz::kClsidStr;

    remove(clsid_key + L"\\InProcServer32");
    remove(clsid_key);

    std::wstring fe_key = L"SOFTWARE\\Classes\\Drive\\shellex\\FolderExtensions\\";
    fe_key += wz::kClsidStr;
    remove(fe_key);

    // Clean up old SSO entry too.
    std::wstring sso_key =
        L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Explorer\\ShellServiceObjects\\";
    sso_key += wz::kClsidStr;
    remove(sso_key);

    return result;
}

} // namespace winzee
