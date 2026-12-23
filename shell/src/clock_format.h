// The clock's own patterns (the settings' "Time" and "Date" formats), with
// nothing of Windows' or DIL's in them: src/clock.cpp reads the time and the
// region's names and calls format_clock(); tests/ checks it as it is.
//
// A pattern is text with tokens in it. One pattern is a time's or a date's
// (the bar shows them on two lines), and `$mm` reads by which it is --
// minutes in a time, the month in a date, as Winzoo had it:
//
//   time   $hh  hours, 24-hour, two digits      $HH  hours, 12-hour, two digits
//          $H   hours, 12-hour, as many as it has
//          $mm  minutes                         $ss  seconds
//          $ap  AM or PM, as the region writes them
//   date   $dddd weekday ("Tuesday")            $ddd  weekday, short ("Tue")
//          $dd  day, two digits                 $d    day, as many as it has
//          $mmmm month's name ("December")      $mmm  month's name, short ("Dec")
//          $mm  month, two digits               $MM   the same (never minutes)
//          $M   month, as many digits as it has
//          $yyyy year                           $yy   year, two digits
//
// An empty pattern is not formatted here at all: it means "as Windows writes
// it for this region" (clock.cpp), the default.
#pragma once

#include <string>

namespace wz {
namespace clock {

struct ClockTime
{
    int year = 2000, month = 1, day = 1;   // month 1..12
    int hour = 0, minute = 0, second = 0;  // hour 0..23
};

// The region's words for one moment (clock.cpp reads them from Windows).
struct ClockNames
{
    std::wstring am = L"AM", pm = L"PM";
    std::wstring weekday, weekday_short;
    std::wstring month, month_short;
};

namespace detail {

inline std::wstring digits(int value, int width)
{
    std::wstring s = std::to_wstring(value < 0 ? 0 : value);
    while ((int)s.size() < width)
        s.insert(s.begin(), L'0');
    return s;
}

// Every `token` in `s` replaced by `with` (what was put in is not searched
// for the same token again).
inline void replace_token(std::wstring& s, const wchar_t* token, const std::wstring& with)
{
    const size_t len = std::wstring(token).size();
    size_t       pos = 0;
    while ((pos = s.find(token, pos)) != std::wstring::npos)
    {
        s.replace(pos, len, with);
        pos += with.size();
    }
}

} // namespace detail

// Whether a time's pattern shows seconds (the clock then ticks each second).
inline bool shows_seconds(const std::string& pattern) { return pattern.find("$ss") != std::string::npos; }

inline std::wstring format_clock(std::wstring s, bool is_time, const ClockTime& t, const ClockNames& n)
{
    using detail::digits;
    using detail::replace_token;
    if (is_time)
    {
        const int h12 = t.hour % 12 == 0 ? 12 : t.hour % 12;
        replace_token(s, L"$hh", digits(t.hour, 2));
        replace_token(s, L"$HH", digits(h12, 2));   // before $H, which it holds
        replace_token(s, L"$H", digits(h12, 1));
        replace_token(s, L"$mm", digits(t.minute, 2));
        replace_token(s, L"$ss", digits(t.second, 2));
        replace_token(s, L"$ap", t.hour < 12 ? n.am : n.pm);
        return s;
    }
    // Each longer token before the shorter one it holds.
    replace_token(s, L"$yyyy", digits(t.year, 4));
    replace_token(s, L"$yy", digits(t.year % 100, 2));
    replace_token(s, L"$dddd", n.weekday);
    replace_token(s, L"$ddd", n.weekday_short);
    replace_token(s, L"$dd", digits(t.day, 2));
    replace_token(s, L"$d", digits(t.day, 1));
    replace_token(s, L"$mmmm", n.month);
    replace_token(s, L"$mmm", n.month_short);
    replace_token(s, L"$mm", digits(t.month, 2));
    replace_token(s, L"$MM", digits(t.month, 2));
    replace_token(s, L"$M", digits(t.month, 1));
    return s;
}

} // namespace clock
} // namespace wz
