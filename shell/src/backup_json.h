// backup.cpp's JSON reader and writer, and the pieces of its path handling
// that need nothing of Windows' or DIL's: moved here unchanged from
// backup.cpp so tests/ compiles and checks them (ASan, mutation
// testing) without the shell around them. backup.cpp is their one user.
#pragma once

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

// ---- a small JSON reader and writer: what the file holds, nothing more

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

struct Reader
{
    const std::string& t;
    size_t             p = 0;
    bool               bad = false;

    void ws()
    {
        while (p < t.size() && (t[p] == ' ' || t[p] == '\t' || t[p] == '\r' || t[p] == '\n'))
            ++p;
    }
    bool eat(char c)
    {
        ws();
        if (p < t.size() && t[p] == c)
        {
            ++p;
            return true;
        }
        return false;
    }
    static void put_utf8(std::string& out, unsigned cp)
    {
        if (cp < 0x80)
            out += (char)cp;
        else if (cp < 0x800)
        {
            out += (char)(0xC0 | (cp >> 6));
            out += (char)(0x80 | (cp & 0x3F));
        }
        else if (cp < 0x10000)
        {
            out += (char)(0xE0 | (cp >> 12));
            out += (char)(0x80 | ((cp >> 6) & 0x3F));
            out += (char)(0x80 | (cp & 0x3F));
        }
        else
        {
            out += (char)(0xF0 | (cp >> 18));
            out += (char)(0x80 | ((cp >> 12) & 0x3F));
            out += (char)(0x80 | ((cp >> 6) & 0x3F));
            out += (char)(0x80 | (cp & 0x3F));
        }
    }
    // Four hex digits, exactly: strtoul took a sign, spaces or "0x", and
    // stopped at the first other character, so "\u12zz" read as U+0012 with
    // the file passed as good.
    unsigned hex4()
    {
        if (p + 4 > t.size())
        {
            bad = true;
            return 0;
        }
        unsigned v = 0;
        for (int k = 0; k < 4; ++k)
        {
            const char c = t[p + k];
            const int  d = c >= '0' && c <= '9'   ? c - '0'
                           : c >= 'a' && c <= 'f' ? c - 'a' + 10
                           : c >= 'A' && c <= 'F' ? c - 'A' + 10
                                                  : -1;
            if (d < 0)
            {
                bad = true;
                return 0;
            }
            v = v * 16 + (unsigned)d;
        }
        p += 4;
        return v;
    }
    std::string str()
    {
        std::string out;
        if (!eat('"'))
        {
            bad = true;
            return out;
        }
        while (p < t.size() && t[p] != '"')
        {
            char c = t[p++];
            if (c != '\\')
            {
                out += c;
                continue;
            }
            if (p >= t.size())
                break;
            char e = t[p++];
            switch (e)
            {
            case 'n': out += '\n'; break;
            case 't': out += '\t'; break;
            case 'r': out += '\r'; break;
            case 'b': out += '\b'; break;
            case 'f': out += '\f'; break;
            case 'u':
            {
                unsigned cp = hex4();
                if (cp >= 0xD800 && cp < 0xDC00)
                {
                    // A high surrogate: paired only with a low one that
                    // follows; anything else leaves it unpaired, and the
                    // \u after it is read as its own escape.
                    unsigned lo = 0;
                    if (p + 6 <= t.size() && t[p] == '\\' && t[p + 1] == 'u')
                    {
                        const size_t back = p;
                        p += 2;
                        lo = hex4();
                        if (lo < 0xDC00 || lo > 0xDFFF)
                        {
                            p  = back;
                            lo = 0;
                        }
                    }
                    cp = lo ? 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00) : 0xFFFD;
                }
                else if (cp >= 0xDC00 && cp <= 0xDFFF)
                    cp = 0xFFFD;   // a low surrogate on its own
                put_utf8(out, cp);
                break;
            }
            default: out += e; break;   // \" \\ \/
            }
        }
        if (p >= t.size())
            bad = true;
        else
            ++p;
        return out;
    }
    Json value(int depth = 0)
    {
        Json v;
        ws();
        if (p >= t.size() || depth > 16)
        {
            bad = true;
            return v;
        }
        char c = t[p];
        if (c == '{')
        {
            ++p;
            v.type = Json::Obj;
            if (eat('}'))
                return v;
            do
            {
                std::string k = str();
                if (!eat(':'))
                {
                    bad = true;
                    return v;
                }
                v.o.emplace_back(std::move(k), value(depth + 1));
            } while (!bad && eat(','));
            if (!eat('}'))
                bad = true;
        }
        else if (c == '[')
        {
            ++p;
            v.type = Json::Arr;
            if (eat(']'))
                return v;
            do
                v.a.push_back(value(depth + 1));
            while (!bad && eat(','));
            if (!eat(']'))
                bad = true;
        }
        else if (c == '"')
        {
            v.type = Json::Str;
            v.s    = str();
        }
        else if (t.compare(p, 4, "true") == 0)
        {
            v.type = Json::Bool;
            v.b    = true;
            p += 4;
        }
        else if (t.compare(p, 5, "false") == 0)
        {
            v.type = Json::Bool;
            p += 5;
        }
        else if (t.compare(p, 4, "null") == 0)
            p += 4;
        else if ((c >= '0' && c <= '9') || (c == '-' && p + 1 < t.size() && t[p + 1] >= '0' && t[p + 1] <= '9'))
        {
            // A JSON number only: its span found by JSON's own grammar first
            // (-? digits, .digits?, e[+-]digits?) and only that handed to
            // strtod -- which, given the rest of the text, also took a hex
            // number ("0x1A" read as 26), "inf" and "nan", none of which
            // JSON has.
            const size_t from   = p;
            auto         digits = [&] {
                const size_t was = p;
                while (p < t.size() && t[p] >= '0' && t[p] <= '9')
                    ++p;
                return p > was;
            };
            if (t[p] == '-')
                ++p;
            digits();
            if (p < t.size() && t[p] == '.')
            {
                ++p;
                if (!digits())
                    bad = true;
            }
            if (p < t.size() && (t[p] == 'e' || t[p] == 'E'))
            {
                ++p;
                if (p < t.size() && (t[p] == '+' || t[p] == '-'))
                    ++p;
                if (!digits())
                    bad = true;
            }
            const std::string span = t.substr(from, p - from);
            char*             end  = nullptr;
            v.n                    = _strtod_l(span.c_str(), &end, c_numbers());
            if (end != span.c_str() + span.size())
                bad = true;
            v.type = Json::Num;
        }
        else
            bad = true;
        return v;
    }
};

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

} // namespace backup
} // namespace wz
