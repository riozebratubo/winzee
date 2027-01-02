// backup.cpp's JSON value and writer, and the pieces of its path handling
// that need nothing of Windows' or of DIL's runtime: here so tests/ compiles
// and checks them (ASan, mutation testing) without the shell around them.
// backup.cpp is their one user. The file is read by DIL's JSON parser
// (dil/json: one translation unit, no runtime under it).
#pragma once

#include "dil/json/dil_json.h"

#include <locale.h>   // _create_locale (c_numbers)
#include <stdlib.h>   // _strtod_l
#include <string.h>   // _strnicmp

#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

namespace wz {
namespace backup {

// ---- a small JSON value and writer: what the file holds, nothing more

// Numbers as JSON writes them, a '.' before the decimals, whatever locale
// the process is in: strtod and printf follow it, and under one with a
// decimal comma (pt-BR) a launch score was written "1,5000" and read back
// as 1. Nothing sets one today; this makes sure.
inline _locale_t c_numbers()
{
    static const _locale_t c = _create_locale(LC_NUMERIC, "C");
    return c;
}

struct Json;
using JsonObj = std::vector<std::pair<std::string, Json>>;   // in the file's order
struct Json
{
    enum Type { Null, Bool, Num, Str, Arr, Obj } type = Null;
    bool                 b = false;
    double               n = 0;
    std::string          s;
    std::vector<Json>    a;
    JsonObj              o;

    const Json* get(const char* k) const
    {
        if (type != Obj)
            return nullptr;
        for (const auto& [key, v] : o)
            if (key == k)
                return &v;
        return nullptr;
    }
};

// ---- the file read: DIL's parser (dil/json), strict JSON and nothing else --
// a string that is not UTF-8, a control character written raw, half a
// surrogate pair, a number JSON has not got are each a file refused -- and
// what it read copied into the plain value above, which is what the import
// reads. Numbers are doubles here, whole or not (whole() makes them
// integers, in range). A key said twice: the last one.

inline Json from_value(const dil::json::Value& v)
{
    Json j;
    switch (v.type())
    {
    case dil::json::Type::Null: break;
    case dil::json::Type::Bool:
        j.type = Json::Bool;
        j.b    = v.to_bool();
        break;
    case dil::json::Type::Int:
    case dil::json::Type::Double:
        j.type = Json::Num;
        j.n    = v.to_double();
        break;
    case dil::json::Type::String:
        j.type = Json::Str;
        j.s    = v.to_string();
        break;
    case dil::json::Type::Array:
        j.type = Json::Arr;
        j.a.reserve(v.size());
        for (const dil::json::Value& e : v)
            j.a.push_back(from_value(e));
        break;
    case dil::json::Type::Object:
        j.type = Json::Obj;
        j.o.reserve(v.size());
        for (const auto& m : v.members())
            j.o.emplace_back(m.first, from_value(m.second));
        break;
    }
    return j;
}

// How deep a backup may nest: none goes past four.
constexpr int kMaxDepth = 16;

// `text` as one JSON value, and nothing after it but spaces. False when it
// is not: `root` is then null, and `why` (when given) says where and what
// ("3:17: expected ',' or '}'").
inline bool read_json(const std::string& text, Json& root, std::string* why = nullptr)
{
    dil::json::Options opt;
    opt.max_depth = kMaxDepth;
    dil::json::Value v;
    dil::json::Error err;
    if (!dil::json::parse(text, v, &err, opt))
    {
        root = Json();
        if (why)
            *why = err.summary();
        return false;
    }
    root = from_value(v);
    return true;
}

inline void quote(std::string& j, const std::string& s)
{
    j += '"';
    for (unsigned char c : s)
    {
        switch (c)
        {
        case '"': j += "\\\""; break;
        case '\\': j += "\\\\"; break;
        case '\n': j += "\\n"; break;
        case '\r': j += "\\r"; break;
        case '\t': j += "\\t"; break;
        default:
            if (c < 0x20)
            {
                char u[8];
                snprintf(u, sizeof u, "\\u%04x", c);
                j += u;
            }
            else
                j += (char)c;
        }
    }
    j += '"';
}

inline void string_list(std::string& j, const std::vector<std::string>& items, const char* indent)
{
    j += "[";
    for (size_t k = 0; k < items.size(); ++k)
    {
        j += k ? ",\n" : "\n";
        j += indent;
        j += "  ";
        quote(j, items[k]);
    }
    if (!items.empty())
    {
        j += "\n";
        j += indent;
    }
    j += "]";
}

// A number from the file as a whole number in [lo, hi]: one out of range (or
// NaN) is clamped, never cast -- a double past the integer's range cast to it
// is undefined ("Trace": -1 cast to a DWORD, "barHeight": 1e10 to an int).
inline int64_t whole(double n, int64_t lo, int64_t hi)
{
    if (!(n >= (double)lo))   // NaN too
        return lo;
    if (n >= (double)hi)
        return hi;
    return (int64_t)n;
}

// A colour from "#RRGGBB"; false when it is not one. Six hex digits exactly,
// as hex4 and settings.cpp's parse_color: strtoul took a sign, spaces or
// "0x", and "#-00001" came in as a colour past 24 bits.
inline bool parse_rgb(const std::string& s, uint32_t& rgb)
{
    if (s.size() != 7 || s[0] != '#')
        return false;
    uint32_t v = 0;
    for (size_t k = 1; k < 7; ++k)
    {
        const char c = s[k];
        const int  d = c >= '0' && c <= '9'   ? c - '0'
                       : c >= 'a' && c <= 'f' ? c - 'a' + 10
                       : c >= 'A' && c <= 'F' ? c - 'A' + 10
                                              : -1;
        if (d < 0)
            return false;
        v = v * 16 + (uint32_t)d;
    }
    rgb = v;
    return true;
}

// ---- Paths that travel to another PC (backup format 2)
//
// A pin, an "Open in" folder, a task button's app and the launch history hold
// paths. Those inside the user's own folders are written with the folder as
// an environment variable -- %LOCALAPPDATA%, %APPDATA%, %USERPROFILE%, the
// longest first (the first two lie in the third) -- so another user name or
// another PC finds them in its own; an import expands them again. Only a
// whole folder name matches ("C:\Users\ann" is not in "C:\Users\anna").

struct Place
{
    std::string token;   // "%USERPROFILE%"
    std::string path;    // "C:\Users\ann"
};

inline bool ends_name(const std::string& s, size_t at)
{
    // What may follow a folder's name: its end, a path's next part, or one
    // of a pin token's own marks (pins.cpp: \x01, \x02, '|').
    return at >= s.size() || s[at] == '\\' || s[at] == '/' || s[at] == '\x01' || s[at] == '\x02' || s[at] == '|' ||
           s[at] == '"';
}

// `s` with each of `places`' folders written as its token (portable(): this
// PC's own folders).
inline std::string portable_in(std::string s, const std::vector<Place>& places)
{
    for (const auto& pl : places)
    {
        if (pl.path.empty())
            continue;
        size_t from = 0;
        for (;;)
        {
            size_t at = std::string::npos;
            for (size_t i = from; i + pl.path.size() <= s.size(); ++i)
                if (_strnicmp(s.c_str() + i, pl.path.c_str(), pl.path.size()) == 0 && ends_name(s, i + pl.path.size()))
                {
                    at = i;
                    break;
                }
            if (at == std::string::npos)
                break;
            s.replace(at, pl.path.size(), pl.token);
            from = at + pl.token.size();
        }
    }
    return s;
}

// The other way, for a text that is not a path alone (a pin's parameters,
// as typed): each of `places`' tokens, without case, written as this PC's
// folder -- those only. Any other %VAR% the user typed stays a variable (it
// is expanded as the app starts), where expanding the whole text put this
// PC's value in its place for good.
inline std::string local_in(std::string s, const std::vector<Place>& places)
{
    for (const auto& pl : places)
    {
        if (pl.path.empty() || pl.token.empty())
            continue;
        size_t from = 0;
        while (from + pl.token.size() <= s.size())
        {
            if (_strnicmp(s.c_str() + from, pl.token.c_str(), pl.token.size()) != 0)
            {
                ++from;
                continue;
            }
            s.replace(from, pl.token.size(), pl.path);
            from += pl.path.size();
        }
    }
    return s;
}

} // namespace backup
} // namespace wz
