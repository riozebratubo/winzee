// What a backup would do, said before it is read in.
//
// A backup is read in whole, and may come from someone else (its paths are
// written to travel to another user or PC): it can pin anything -- a program
// on a network share, a script, a command interpreter -- under any name (a
// pin's own "Name") and with any parameters, and it sets Winzee's Explorer options and Windows' Force
// close setting. None of that is refused. All of it is counted here and
// shown to the user, who then says yes or no (backup.cpp import_ask).
//
// Nothing of Windows' or DIL's, as backup_json.h: tests/ checks it as it is.
#pragma once

#include "src/backup_json.h"

#include <string>
#include <utility>
#include <vector>

namespace wz {
namespace backup {

// A pinned group's token starts with these two (pins.cpp kSep, kMarker):
//   \x01 F <name> [\x03 <options>] [\x02 <cover>] \x01 <app> \x01 <app> ...
inline constexpr char kGroupSep    = '\x01';
inline constexpr char kGroupMarker = 'F';

inline bool is_group_pin(const std::string& token)
{
    return token.size() >= 2 && token[0] == kGroupSep && token[1] == kGroupMarker;
}

// The paths a pin's token starts: an app's own, or each of a group's apps'.
inline std::vector<std::string> pin_targets(const std::string& token)
{
    std::vector<std::string> out;
    if (token.empty())
        return out;
    if (!is_group_pin(token))
    {
        out.push_back(token);
        return out;
    }
    size_t at = token.find(kGroupSep, 2);   // past the group's name, options and cover
    while (at != std::string::npos)
    {
        const size_t end = token.find(kGroupSep, at + 1);
        std::string  app = token.substr(at + 1, end == std::string::npos ? std::string::npos : end - at - 1);
        if (!app.empty())
            out.push_back(std::move(app));
        at = end;
    }
    return out;
}

inline std::string lower_ascii(std::string s)
{
    for (char& c : s)
        if (c >= 'A' && c <= 'Z')
            c = (char)(c - 'A' + 'a');
    return s;
}

// On another computer: a UNC path (two slashes of either kind, then a
// server), or the long form of one (two slashes, '?', "UNC"). Not this
// computer's own long or device paths (two slashes, then '?' or '.').
inline bool is_network_path(const std::string& path)
{
    std::string p = lower_ascii(path);
    for (char& c : p)
        if (c == '/')
            c = '\\';
    if (p.size() < 3 || p[0] != '\\' || p[1] != '\\')
        return false;
    if (p[2] != '?' && p[2] != '.')
        return true;
    // "\\?\UNC\server\..." is a share; "\\?\C:\..." and "\\.\..." are local.
    return p.size() >= 8 && p[3] == '\\' && p.compare(4, 4, "unc\\") == 0;
}

// A script, or a program that runs whatever it is handed: what a pin that
// looks like an app may hide. By the file's name alone (nothing is opened).
inline bool runs_commands(const std::string& path)
{
    std::string p = lower_ascii(path);
    while (!p.empty() && (p.back() == '"' || p.back() == ' '))
        p.pop_back();
    const size_t      slash = p.find_last_of("\\/");
    const std::string file  = slash == std::string::npos ? p : p.substr(slash + 1);
    const size_t      dot   = file.rfind('.');
    const std::string ext   = dot == std::string::npos ? std::string() : file.substr(dot);
    static const char* const kScripts[] = { ".bat", ".cmd", ".ps1", ".vbs", ".vbe", ".js",  ".jse", ".wsf",
                                            ".wsh", ".hta", ".scr", ".pif", ".com", ".msi", ".reg", ".cpl" };
    for (const char* e : kScripts)
        if (ext == e)
            return true;
    static const char* const kRunners[] = { "cmd.exe",     "powershell.exe", "pwsh.exe",     "wscript.exe",
                                            "cscript.exe", "mshta.exe",      "rundll32.exe", "regsvr32.exe",
                                            "msiexec.exe", "wt.exe",         "conhost.exe",  "bash.exe",
                                            "wsl.exe" };
    for (const char* r : kRunners)
        if (file == r)
            return true;
    return false;
}

struct ImportSummary
{
    int settings  = 0;   // settings the file sets
    int bar_apps  = 0;   // apps pinned to the bars (a group's apps each count)
    int menu_apps = 0;   // ...and to the apps menu
    int groups    = 0;   // pinned groups
    // Pinned apps to look at before saying yes, each once.
    std::vector<std::string> network;    // on another computer
    std::vector<std::string> commands;   // a script, or a program that runs commands
    // Pins shown under a name of the file's own: the name, and what it starts.
    std::vector<std::pair<std::string, std::string>> named;
    // Pins started with parameters the file gives them: what starts, and those.
    std::vector<std::pair<std::string, std::string>> params;
    // Winzee's Explorer options the file sets (their names), and Windows'
    // Force close: -1 not said, else 0 or 1.
    std::vector<std::string> explorer;
    int                      end_task = -1;

    bool has_warnings() const { return !network.empty() || !commands.empty() || !named.empty() || !params.empty(); }
};

inline ImportSummary summarize(const Json& root)
{
    ImportSummary s;
    if (const Json* set = root.get("settings"); set && set->type == Json::Obj)
        s.settings = (int)set->o.size();
    auto note = [](std::vector<std::string>& list, const std::string& path) {
        for (const auto& had : list)
            if (had == path)
                return;
        list.push_back(path);
    };
    if (const Json* pins = root.get("pins"))
        for (const bool bar : { true, false })
        {
            const Json* byMon = pins->get(bar ? "bar" : "menu");
            if (!byMon || byMon->type != Json::Obj)
                continue;
            for (const auto& entry : byMon->o)
                for (const auto& v : entry.second.a)
                {
                    if (v.type != Json::Str || v.s.empty())
                        continue;
                    if (is_group_pin(v.s))
                        ++s.groups;
                    for (const auto& path : pin_targets(v.s))
                    {
                        ++(bar ? s.bar_apps : s.menu_apps);
                        if (is_network_path(path))
                            note(s.network, path);
                        if (runs_commands(path))
                            note(s.commands, path);
                    }
                }
        }
    if (const Json* names = root.get("pinName"); names && names->type == Json::Obj)
        for (const auto& entry : names->o)
            if (entry.second.type == Json::Str && !entry.second.s.empty())
                s.named.emplace_back(entry.second.s, entry.first);
    if (const Json* params = root.get("pinParams"); params && params->type == Json::Obj)
        for (const auto& entry : params->o)
            if (entry.second.type == Json::Str && !entry.second.s.empty())
                s.params.emplace_back(entry.first, entry.second.s);
    if (const Json* ex = root.get("explorer"); ex && ex->type == Json::Obj)
        for (const auto& entry : ex->o)
            if (entry.second.type == Json::Num)
                s.explorer.push_back(entry.first);
    if (const Json* win = root.get("windows"))
        if (const Json* et = win->get("taskbarEndTask"); et && et->type == Json::Bool)
            s.end_task = et->b ? 1 : 0;
    return s;
}

} // namespace backup
} // namespace wz
