// The clock's patterns (shell/src/clock_format.h): what the settings' "Time"
// and "Date" formats turn into. No Windows, no DIL runtime.

#include "dil/test/dil_test.h"

#include "src/clock_format.h"

#include <string>

using wz::clock::ClockNames;
using wz::clock::ClockTime;
using wz::clock::format_clock;
using wz::clock::shows_seconds;

namespace {

// The tests' texts are ASCII: narrowed so a failure prints both values.
std::string narrow(const std::wstring& w) { return std::string(w.begin(), w.end()); }

std::string time_of(const wchar_t* pattern, int hour, int minute, int second = 0, const ClockNames& n = {})
{
    ClockTime t;
    t.hour   = hour;
    t.minute = minute;
    t.second = second;
    return narrow(format_clock(pattern, true, t, n));
}

std::string date_of(const wchar_t* pattern, int year, int month, int day, const ClockNames& n = {})
{
    ClockTime t;
    t.year  = year;
    t.month = month;
    t.day   = day;
    return narrow(format_clock(pattern, false, t, n));
}

ClockNames english()
{
    ClockNames n;
    n.weekday       = L"Tuesday";
    n.weekday_short = L"Tue";
    n.month         = L"December";
    n.month_short   = L"Dec";
    return n;
}

} // namespace

// ---- a time

DIL_TEST(ClockTime, twenty_four_hours_padded)
{
    COMPARE(time_of(L"$hh:$mm", 7, 5), std::string("07:05"));
    COMPARE(time_of(L"$hh:$mm", 23, 59), std::string("23:59"));
    COMPARE(time_of(L"$hh:$mm", 0, 0), std::string("00:00"));
}

DIL_TEST(ClockTime, twelve_hours_noon_and_midnight_are_twelve)
{
    COMPARE(time_of(L"$H:$mm $ap", 0, 30), std::string("12:30 AM"));
    COMPARE(time_of(L"$H:$mm $ap", 12, 30), std::string("12:30 PM"));
    COMPARE(time_of(L"$H:$mm $ap", 13, 5), std::string("1:05 PM"));
    COMPARE(time_of(L"$HH:$mm", 13, 5), std::string("01:05"));
    COMPARE(time_of(L"$HH:$mm", 11, 5), std::string("11:05"));
}

DIL_TEST(ClockTime, seconds)
{
    COMPARE(time_of(L"$hh:$mm:$ss", 9, 8, 7), std::string("09:08:07"));
    VERIFY(shows_seconds("$hh:$mm:$ss"));
    VERIFY(!shows_seconds("$hh:$mm"));
    VERIFY(!shows_seconds(""));
}

DIL_TEST(ClockTime, the_regions_own_am_and_pm)
{
    ClockNames n;
    n.am = L"a.m.";
    n.pm = L"p.m.";
    COMPARE(time_of(L"$H $ap", 9, 0, 0, n), std::string("9 a.m."));
    COMPARE(time_of(L"$H $ap", 21, 0, 0, n), std::string("9 p.m."));
}

DIL_TEST(ClockTime, a_token_twice_and_text_around_it)
{
    COMPARE(time_of(L"[$hh] $hh h $mm min", 4, 2), std::string("[04] 04 h 02 min"));
    // No token: the text as it is; a lone '$' too.
    COMPARE(time_of(L"now", 4, 2), std::string("now"));
    COMPARE(time_of(L"$ $x", 4, 2), std::string("$ $x"));
}

DIL_TEST(ClockTime, a_date_token_in_a_time_is_left_alone)
{
    // $mm is minutes here; the date's own tokens are no time's.
    COMPARE(time_of(L"$dd $yyyy $mm", 1, 9), std::string("$dd $yyyy 09"));
}

// ---- a date

DIL_TEST(ClockDate, day_month_year)
{
    COMPARE(date_of(L"$dd/$mm/$yyyy", 2026, 12, 3), std::string("03/12/2026"));
    COMPARE(date_of(L"$mm/$dd/$yy", 2026, 1, 31), std::string("01/31/26"));
    COMPARE(date_of(L"$yyyy-$MM-$dd", 2007, 4, 9), std::string("2007-04-09"));
}

DIL_TEST(ClockDate, unpadded_day_and_month)
{
    COMPARE(date_of(L"$d/$M/$yy", 2026, 3, 4), std::string("4/3/26"));
    COMPARE(date_of(L"$d/$M", 2026, 12, 25), std::string("25/12"));
}

DIL_TEST(ClockDate, year_of_two_digits_is_padded)
{
    COMPARE(date_of(L"$yy", 2005, 1, 1), std::string("05"));
    COMPARE(date_of(L"$yy", 2100, 1, 1), std::string("00"));
}

DIL_TEST(ClockDate, names_long_before_short)
{
    const ClockNames n = english();
    COMPARE(date_of(L"$dddd, $d $mmmm", 2026, 12, 22, n), std::string("Tuesday, 22 December"));
    COMPARE(date_of(L"$ddd $dd $mmm", 2026, 12, 22, n), std::string("Tue 22 Dec"));
    // All of them at once: each longer token is taken before the shorter one it holds.
    COMPARE(date_of(L"$dddd $ddd $dd $d|$mmmm $mmm $mm $MM $M", 2026, 12, 2, n),
            std::string("Tuesday Tue 02 2|December Dec 12 12 12"));
}

DIL_TEST(ClockDate, the_time_tokens_in_a_date_are_left_alone)
{
    COMPARE(date_of(L"$hh $ss $dd", 2026, 12, 22), std::string("$hh $ss 22"));
}
