#include "src/winzoo_import.h"

#include "src/settings.h"
#include "src/store.h"

#include "dil/runtime/dil_log.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cwchar>
#include <string>
#include <vector>

namespace wz {
namespace winzoo_import {

namespace {

constexpr wchar_t kWinzooKey[] = L"Software\\Winzoo";
constexpr char    kMetaKey[]   = "winzoo.imported";

bool read_dword(HKEY k, const std::wstring& name, DWORD& out)
{
    DWORD type = 0, size = sizeof out;
    return ::RegQueryValueExW(k, name.c_str(), nullptr, &type, (BYTE*)&out, &size) == ERROR_SUCCESS
           && type == REG_DWORD;
}

// REG_SZ or REG_MULTI_SZ, as UTF-16 with its NULs.
bool read_raw(HKEY k, const std::wstring& name, DWORD want, std::wstring& out)
{
    DWORD type = 0, size = 0;
    if (::RegQueryValueExW(k, name.c_str(), nullptr, &type, nullptr, &size) != ERROR_SUCCESS || type != want)
        return false;
    out.assign(size / sizeof(wchar_t) + 1, L'\0');
    if (::RegQueryValueExW(k, name.c_str(), nullptr, &type, (BYTE*)out.data(), &size) != ERROR_SUCCESS)
        return false;
    out.resize(size / sizeof(wchar_t));
    return true;
}

bool read_string(HKEY k, const std::wstring& name, std::string& out)
{
    std::wstring w;
    if (!read_raw(k, name, REG_SZ, w))
        return false;
    while (!w.empty() && w.back() == L'\0')
        w.pop_back();
    out = store::narrow(w);
    return true;
}

bool read_multi(HKEY k, const std::wstring& name, std::vector<std::string>& out)
{
    std::wstring w;
    if (!read_raw(k, name, REG_MULTI_SZ, w))
        return false;
    out.clear();
    const wchar_t* p   = w.c_str();
    const wchar_t* end = p + w.size();
    while (p < end && *p)
    {
        size_t n = wcslen(p);
        out.push_back(store::narrow(std::wstring(p, n)));
        p += n + 1;
    }
    return true;
}

// winzoo's value name for a setting: its member's name, first letter upper.
std::wstring value_name(const std::string& key)
{
    std::wstring w = store::widen(key);
    if (!w.empty())
        w[0] = (wchar_t)towupper(w[0]);
    return w;
}

// "PinnedPaths_DISPLAY1" -> { "DISPLAY1", paths } for every value with the prefix.
void per_monitor(HKEY k, const wchar_t* prefix, store::PinList list, int& lists)
{
    DWORD count = 0, longest = 0;
    if (::RegQueryInfoKeyW(k, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, &count, &longest, nullptr,
                           nullptr, nullptr) != ERROR_SUCCESS)
        return;
    size_t                    plen = wcslen(prefix);
    std::vector<std::wstring> names;
    std::wstring              buf(longest + 1, L'\0');
    for (DWORD n = 0; n < count; ++n)
    {
        DWORD len = (DWORD)buf.size(), type = 0;
        if (::RegEnumValueW(k, n, buf.data(), &len, nullptr, &type, nullptr, nullptr) != ERROR_SUCCESS)
            continue;
        if (type == REG_MULTI_SZ && len > plen && wcsncmp(buf.c_str(), prefix, plen) == 0)
            names.emplace_back(buf.c_str(), len);
    }
    for (const auto& name : names)
    {
        std::vector<std::string> paths;
        if (read_multi(k, name, paths))
        {
            store::set_pins(list, store::narrow(name.substr(plen)), paths);
            ++lists;
        }
    }
}

} // namespace

void run_once()
{
    if (!store::is_open() || !store::meta(kMetaKey).empty())
        return;
    // No mark read is not "never imported": the read may have failed
    // (winzee.db busy). Where Winzee keeps settings or pins of its own
    // already, Winzoo's old ones written over them would lose the user's.
    // A first start has none.
    if (store::has_user_data())
    {
        dil::log_warning("winzee", "winzoo import: its mark could not be read, and winzee.db is in use: nothing imported");
        return;
    }

    HKEY k = nullptr;
    if (::RegOpenKeyExW(HKEY_CURRENT_USER, kWinzooKey, 0, KEY_READ, &k) != ERROR_SUCCESS)
    {
        store::set_meta(kMetaKey, "none");
        return;
    }

    // One transaction, and one change said as it ends (settings::Batch).
    settings::Batch batch;
    int             values = 0;
    for (const auto& key : settings::keys())
    {
        std::wstring name = value_name(key);
        switch (settings::kind(key.c_str()))
        {
        case settings::Bool:
        {
            DWORD v = 0;
            if (read_dword(k, name, v)) { settings::set_bool(key.c_str(), v != 0); ++values; }
            break;
        }
        case settings::Int:
        {
            DWORD v = 0;
            if (read_dword(k, name, v)) { settings::set_int(key.c_str(), (int)v); ++values; }
            break;
        }
        case settings::Color:
        {
            DWORD v = 0;   // a COLORREF: 0x00BBGGRR
            if (read_dword(k, name, v))
            {
                settings::set_color(key.c_str(), (GetRValue(v) << 16) | (GetGValue(v) << 8) | GetBValue(v));
                ++values;
            }
            break;
        }
        case settings::Text:
        {
            std::string v;
            if (read_string(k, name, v)) { settings::set_text(key.c_str(), v); ++values; }
            break;
        }
        }
    }

    int                      lists = 0;
    std::vector<std::string> paths;
    if (read_multi(k, L"PinnedPaths", paths))        { store::set_pins(store::BarPins, "", paths); ++lists; }
    if (read_multi(k, L"AppMenuPinnedPaths", paths)) { store::set_pins(store::MenuPins, "", paths); ++lists; }
    per_monitor(k, L"PinnedPaths_", store::BarPins, lists);
    per_monitor(k, L"AppMenuPins_", store::MenuPins, lists);
    if (read_multi(k, L"TrayIconOrder", paths))
        store::set_tray_order(paths);

    ::RegCloseKey(k);
    store::set_meta(kMetaKey, "registry");
    dil::log_info("winzee", "winzoo import: %d settings, %d pinned lists", values, lists);
}

} // namespace winzoo_import
} // namespace wz
