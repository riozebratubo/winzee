#include "src/end_task_setting.h"

#include "dil/runtime/dil_log.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace wz {
namespace end_task_setting {

namespace {

constexpr const wchar_t* kValue = L"TaskbarEndTask";
// Released Windows 11 (Moment 4 and later).
constexpr const wchar_t* kCurrent = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced\\TaskbarDeveloperSettings";
// 2023 Dev Channel builds (23466 and on), before the rename.
constexpr const wchar_t* kOld = L"Software\\Microsoft\\Windows\\CurrentVersion\\DeveloperSettings";

struct Build
{
    DWORD number = 0;   // CurrentBuildNumber
    DWORD ubr    = 0;   // its update revision
};

// The build, as Windows' own version keys say it (GetVersionEx is shimmed
// for an app without a manifest saying which Windows it knows).
const Build& build()
{
    static const Build b = [] {
        Build out;
        constexpr const wchar_t* key = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion";
        wchar_t text[16] = {};
        DWORD   size     = sizeof text;
        if (::RegGetValueW(HKEY_LOCAL_MACHINE, key, L"CurrentBuildNumber", RRF_RT_REG_SZ, nullptr, text, &size) ==
            ERROR_SUCCESS)
            out.number = wcstoul(text, nullptr, 10);
        size = sizeof out.ubr;
        ::RegGetValueW(HKEY_LOCAL_MACHINE, key, L"UBR", RRF_RT_REG_DWORD, nullptr, &out.ubr, &size);
        dil::log_info("winzee", "end task setting: Windows build %lu.%lu", out.number, out.ubr);
        return out;
    }();
    return b;
}

bool is_dev_2023(const Build& b) { return b.number >= 23466 && b.number < 24000; }

// Windows has the setting: Moment 4 on 22621 / 22631, the 2023 Dev builds,
// and every later build.
bool windows_has(const Build& b)
{
    if (b.number == 22621 || b.number == 22631)
        return b.ubr >= 2361;
    return b.number > 22631;
}

bool key_exists(const wchar_t* path)
{
    HKEY k = nullptr;
    if (::RegOpenKeyExW(HKEY_CURRENT_USER, path, 0, KEY_QUERY_VALUE, &k) != ERROR_SUCCESS)
        return false;
    ::RegCloseKey(k);
    return true;
}

bool value_exists(const wchar_t* path)
{
    return ::RegGetValueW(HKEY_CURRENT_USER, path, kValue, RRF_RT_REG_DWORD, nullptr, nullptr, nullptr) ==
           ERROR_SUCCESS;
}

// Where it is on this Windows. The key Windows made wins (it is made the
// first time the setting is switched on); with neither there yet, the build.
// Looked at each time: switching it from Windows' Settings may make the key.
const wchar_t* place()
{
    if (key_exists(kCurrent))
        return kCurrent;
    if (value_exists(kOld))
        return kOld;
    return is_dev_2023(build()) ? kOld : kCurrent;
}

} // namespace

bool on()
{
    DWORD value = 0, size = sizeof value;
    return ::RegGetValueW(HKEY_CURRENT_USER, place(), kValue, RRF_RT_REG_DWORD, nullptr, &value, &size) ==
               ERROR_SUCCESS &&
           value != 0;
}

bool set(bool v)
{
    const wchar_t* path  = place();
    const DWORD    value = v ? 1 : 0;
    // As Windows' Settings writes it: the key made if it is not there yet.
    const LSTATUS rc = ::RegSetKeyValueW(HKEY_CURRENT_USER, path, kValue, REG_DWORD, &value, sizeof value);
    const char*   where = path == kOld ? "DeveloperSettings" : "Explorer\\Advanced\\TaskbarDeveloperSettings";
    if (rc != ERROR_SUCCESS)
        dil::log_warning("winzee", "end task setting: not set in %s (%ld)", where, (long)rc);
    else
        dil::log_info("winzee", "end task setting: %s in %s", v ? "on" : "off", where);
    return rc == ERROR_SUCCESS;
}

std::string windows_page()
{
    const Build& b = build();
    if (!windows_has(b))
        return {};
    // 25H2 (26200) and later moved the For developers page's settings to
    // System > Advanced.
    return b.number >= 26200 ? "Settings > System > Advanced" : "Settings > System > For developers";
}

} // namespace end_task_setting
} // namespace wz
