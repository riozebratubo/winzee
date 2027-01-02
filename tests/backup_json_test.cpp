// The backup file's reader and writer (shell/src/backup_json.h): what a file
// from another PC, an older Winzee or a hand's edit may hold, read without
// taking it at its word. No Windows desktop, no DIL runtime.

#include "dil/test/dil_test.h"

#include "src/backup_json.h"

#include <climits>
#include <cmath>
#include <string>
#include <vector>

using wz::backup::Json;
using wz::backup::Place;

namespace {

// A whole text read as import_from() reads it: one value, and nothing after
// it but spaces.
bool read(const std::string& text, Json& out)
{
    return wz::backup::read_json(text, out);
}

std::string quoted(const std::string& s)
{
    std::string j;
    wz::backup::quote(j, s);
    return j;
}

} // namespace

// ---- the reader

DIL_TEST(BackupReader, an_object_of_every_kind)
{
    Json root;
    VERIFY(read(R"({ "winzee": 2, "on": true, "off": false, "list": [1, "x"], "none": null, "n": -1.5 })", root));
    COMPARE((int)root.type, (int)Json::Obj);
    VERIFY(root.get("winzee") != nullptr);
    COMPARE(root.get("winzee")->n, 2.0);
    COMPARE(root.get("on")->b, true);
    COMPARE((int)root.get("off")->type, (int)Json::Bool);
    COMPARE(root.get("off")->b, false);
    COMPARE(root.get("list")->a.size(), (size_t)2);
    COMPARE(root.get("list")->a[1].s, std::string("x"));
    COMPARE((int)root.get("none")->type, (int)Json::Null);
    COMPARE(root.get("n")->n, -1.5);
    VERIFY(root.get("missing") == nullptr);
}

DIL_TEST(BackupReader, keys_stay_in_the_files_order)
{
    Json root;
    VERIFY(read(R"({ "b": 1, "a": 2, "c": 3 })", root));
    COMPARE(root.o.size(), (size_t)3);
    COMPARE(root.o[0].first, std::string("b"));
    COMPARE(root.o[1].first, std::string("a"));
    COMPARE(root.o[2].first, std::string("c"));
}

DIL_TEST(BackupReader, empty_object_and_list)
{
    Json root;
    VERIFY(read("{}", root));
    COMPARE((int)root.type, (int)Json::Obj);
    VERIFY(read(" [ ] ", root));
    COMPARE((int)root.type, (int)Json::Arr);
    COMPARE(root.a.size(), (size_t)0);
}

DIL_TEST(BackupReader, string_escapes)
{
    Json v;
    VERIFY(read(R"("a\n\t\"\\\/b")", v));
    COMPARE(v.s, std::string("a\n\t\"\\/b"));
}

DIL_TEST(BackupReader, unicode_escapes_become_utf8)
{
    Json v;
    VERIFY(read(R"("\u00e9")", v));
    COMPARE(v.s, std::string("\xC3\xA9"));                   // e acute
    VERIFY(read(R"("\ud83d\ude00")", v));
    COMPARE(v.s, std::string("\xF0\x9F\x98\x80"));           // a surrogate pair: one character
    VERIFY(read(R"("\u20AC")", v));
    COMPARE(v.s, std::string("\xE2\x82\xAC"));               // upper-case hex digits too
}

DIL_TEST(BackupReader, half_a_surrogate_pair_is_refused)
{
    Json v;
    VERIFY(!read(R"("\ud83d")", v));
    VERIFY(!read(R"("\ude00x")", v));
    VERIFY(!read(R"("\ud83d\u0041")", v));
}

DIL_TEST(BackupReader, hex_digits_exactly)
{
    Json v;
    VERIFY(!read(R"("\u12zz")", v));
    VERIFY(!read(R"("\u+123")", v));
    VERIFY(!read(R"("\u12")", v));
}

DIL_TEST(BackupReader, strict_json_only)
{
    Json v;
    VERIFY(!read("\"\xC3\x28\"", v));          // not UTF-8
    VERIFY(!read("\"\xED\xA0\x80\"", v));      // a surrogate written as UTF-8
    VERIFY(!read("\"a\tb\"", v));              // a control character written raw
    VERIFY(!read(R"("\q")", v));                // an escape JSON has not got
    VERIFY(!read("01", v));                     // a leading zero
    VERIFY(!read("[1, 2,]", v));                // a comma with nothing after it
    VERIFY(!read("{ \"a\": 1 } // why", v));    // a comment
    VERIFY(read("\xEF\xBB\xBF{}", v));          // a byte order mark, as Notepad saves one
    COMPARE((int)v.type, (int)Json::Obj);
}

DIL_TEST(BackupReader, a_key_said_twice_is_its_last)
{
    Json root;
    VERIFY(read(R"({ "a": 1, "b": 2, "a": 3 })", root));
    COMPARE(root.o.size(), (size_t)2);
    COMPARE(root.get("a")->n, 3.0);
}

DIL_TEST(BackupReader, why_it_is_refused_is_said)
{
    Json        v;
    std::string why;
    VERIFY(!wz::backup::read_json("{ \"a\": 1\n  \"b\": 2 }", v, &why));
    VERIFY(why.compare(0, 2, "2:") == 0);       // the line it stopped at
    COMPARE((int)v.type, (int)Json::Null);
}

DIL_TEST(BackupReader, a_whole_number_past_a_double_is_still_a_number)
{
    Json v;
    VERIFY(read("12345678901234567890123", v));
    COMPARE((int)v.type, (int)Json::Num);
}

DIL_TEST(BackupReader, what_is_broken_is_said)
{
    Json v;
    VERIFY(!read("", v));
    VERIFY(!read(R"("never ended)", v));
    VERIFY(!read(R"({ "a": 1 )", v));
    VERIFY(!read(R"({ "a" 1 })", v));
    VERIFY(!read(R"([1, 2)", v));
    VERIFY(!read("what", v));
}

DIL_TEST(BackupReader, numbers_as_json_has_them_only)
{
    Json v;
    VERIFY(read("-12.5e+2", v));
    COMPARE(v.n, -1250.0);
    VERIFY(read("0", v));
    COMPARE(v.n, 0.0);
    // What strtod takes besides: hex, infinity, not-a-number, a sign ahead.
    for (const char* text : { "0x1A", "inf", "nan", "NaN", "+1", ".5", "1.", "1e", "-", "--1" })
        VERIFY(!read(text, v));
}

DIL_TEST(BackupReader, something_after_the_value_is_seen)
{
    // Two backups run together read as the first alone: the caller's check
    // (nothing but spaces after it) is what refuses them.
    Json v;
    VERIFY(read("{} \r\n\t", v));
    VERIFY(!read("{} {}", v));
    VERIFY(!read("{} x", v));
}

DIL_TEST(BackupReader, nesting_has_an_end)
{
    Json v;
    VERIFY(read(std::string(10, '[') + std::string(10, ']'), v));
    VERIFY(read(std::string(16, '[') + std::string(16, ']'), v));
    // Past what any backup holds: refused, not followed down the stack.
    VERIFY(!read(std::string(17, '[') + std::string(17, ']'), v));
    VERIFY(!read(std::string(200, '[') + std::string(200, ']'), v));
}

// ---- the writer

DIL_TEST(BackupWriter, quote_escapes_what_json_must)
{
    COMPARE(quoted("plain"), std::string(R"("plain")"));
    COMPARE(quoted("a\"b\\c"), std::string(R"("a\"b\\c")"));
    COMPARE(quoted("line\nnext\ttab\r"), std::string(R"("line\nnext\ttab\r")"));
    // A pin token's own marks (pins.cpp: \x01, \x02) are control characters.
    COMPARE(quoted(std::string(1, '\x01') + "F" + std::string(1, '\x02')), std::string(R"("\u0001F\u0002")"));
}

DIL_TEST(BackupWriter, what_is_written_reads_back_the_same)
{
    const std::string token = std::string(1, '\x01') + "FTools" + std::string(1, '\x03') + "ic4" + std::string(1, '\x01') +
                              "C:\\Program Files\\A \"quoted\" app\\a.exe" + std::string(1, '\x01') + "D:\\caf\xC3\xA9\\b.lnk";
    Json v;
    VERIFY(read(quoted(token), v));
    COMPARE(v.s, token);
}

DIL_TEST(BackupWriter, string_list_layout)
{
    std::string j;
    wz::backup::string_list(j, {}, "  ");
    COMPARE(j, std::string("[]"));
    j.clear();
    wz::backup::string_list(j, { "a", "b" }, "  ");
    COMPARE(j, std::string("[\n    \"a\",\n    \"b\"\n  ]"));
    Json v;
    VERIFY(read(j, v));
    COMPARE(v.a.size(), (size_t)2);
}

// ---- numbers and colours taken from a file

DIL_TEST(BackupValues, whole_clamps_and_never_casts_out_of_range)
{
    using wz::backup::whole;
    COMPARE(whole(3.9, 0, 10), (int64_t)3);
    COMPARE(whole(-1.0, 0, 0xFFFFFFFFLL), (int64_t)0);        // "Trace": -1 as a DWORD
    COMPARE(whole(1e10, INT_MIN, INT_MAX), (int64_t)INT_MAX);  // a number past an int
    COMPARE(whole(-1e10, INT_MIN, INT_MAX), (int64_t)INT_MIN);
    COMPARE(whole(std::nan(""), 5, 10), (int64_t)5);           // NaN: the low end
    COMPARE(whole(1e300, 0, INT64_MAX), INT64_MAX);
}

DIL_TEST(BackupValues, a_colour_is_six_hex_digits)
{
    using wz::backup::parse_rgb;
    uint32_t rgb = 0;
    VERIFY(parse_rgb("#1E1e1E", rgb));
    COMPARE(rgb, (uint32_t)0x1E1E1E);
    VERIFY(parse_rgb("#000000", rgb));
    COMPARE(rgb, (uint32_t)0);
    rgb = 7;
    VERIFY(!parse_rgb("#-00001", rgb));
    VERIFY(!parse_rgb("#0x1F2F", rgb));
    VERIFY(!parse_rgb("#12345", rgb));
    VERIFY(!parse_rgb("#1234567", rgb));
    VERIFY(!parse_rgb("123456", rgb));
    VERIFY(!parse_rgb("", rgb));
    COMPARE(rgb, (uint32_t)7);   // left as it was
}

// ---- paths written to travel to another user or PC

namespace {
// As backup.cpp's places(): the longest first (the first two lie in the third).
std::vector<Place> ann()
{
    return { { "%LOCALAPPDATA%", "C:\\Users\\ann\\AppData\\Local" },
             { "%APPDATA%", "C:\\Users\\ann\\AppData\\Roaming" },
             { "%USERPROFILE%", "C:\\Users\\ann" } };
}
} // namespace

DIL_TEST(BackupPaths, a_user_folder_becomes_its_variable)
{
    using wz::backup::portable_in;
    COMPARE(portable_in("C:\\Users\\ann\\AppData\\Local\\App\\a.exe", ann()), std::string("%LOCALAPPDATA%\\App\\a.exe"));
    COMPARE(portable_in("C:\\Users\\ann\\AppData\\Roaming\\b.lnk", ann()), std::string("%APPDATA%\\b.lnk"));
    COMPARE(portable_in("C:\\Users\\ann\\Desktop\\c.lnk", ann()), std::string("%USERPROFILE%\\Desktop\\c.lnk"));
    COMPARE(portable_in("C:\\Users\\ann", ann()), std::string("%USERPROFILE%"));
}

DIL_TEST(BackupPaths, without_case)
{
    COMPARE(wz::backup::portable_in("c:\\USERS\\Ann\\Desktop\\c.lnk", ann()), std::string("%USERPROFILE%\\Desktop\\c.lnk"));
}

DIL_TEST(BackupPaths, only_a_whole_folder_name)
{
    using wz::backup::portable_in;
    // "ann" is not in "anna".
    COMPARE(portable_in("C:\\Users\\anna\\a.exe", ann()), std::string("C:\\Users\\anna\\a.exe"));
    COMPARE(portable_in("C:\\Program Files\\a.exe", ann()), std::string("C:\\Program Files\\a.exe"));
    COMPARE(portable_in("", ann()), std::string(""));
}

DIL_TEST(BackupPaths, every_path_of_a_group_token)
{
    const std::string sep(1, '\x01');
    const std::string token = sep + "FTools" + sep + "C:\\Users\\ann\\a.exe" + sep + "C:\\Users\\ann\\AppData\\Local\\b.exe";
    COMPARE(wz::backup::portable_in(token, ann()),
            sep + "FTools" + sep + "%USERPROFILE%\\a.exe" + sep + "%LOCALAPPDATA%\\b.exe");
}

DIL_TEST(BackupPaths, a_place_not_known_is_skipped)
{
    std::vector<Place> places = ann();
    places.push_back({ "%NOWHERE%", "" });
    COMPARE(wz::backup::portable_in("C:\\Users\\ann\\x", places), std::string("%USERPROFILE%\\x"));
}

// ---- a pin's parameters: a text with paths in it, there and back

DIL_TEST(BackupParams, the_user_folders_in_them_travel)
{
    using wz::backup::portable_in;
    COMPARE(portable_in("--open \"C:\\Users\\ann\\notes.txt\" -v", ann()),
            std::string("--open \"%USERPROFILE%\\notes.txt\" -v"));
    COMPARE(portable_in("--data=C:\\Users\\ann\\AppData\\Local\\App --home \"C:\\Users\\ann\"", ann()),
            std::string("--data=%LOCALAPPDATA%\\App --home \"%USERPROFILE%\""));
    // A folder's name may go on after a blank ("C:\Users\ann b"): one
    // followed by a blank is left as typed.
    COMPARE(portable_in("-d C:\\Users\\ann -x", ann()), std::string("-d C:\\Users\\ann -x"));
}

DIL_TEST(BackupParams, come_back_as_this_users_and_nothing_else_is_expanded)
{
    using wz::backup::local_in;
    const std::vector<Place> bob = { { "%LOCALAPPDATA%", "D:\\Home\\bob\\AppData\\Local" },
                                     { "%APPDATA%", "D:\\Home\\bob\\AppData\\Roaming" },
                                     { "%USERPROFILE%", "D:\\Home\\bob" } };
    COMPARE(local_in("--open \"%USERPROFILE%\\notes.txt\" -v", bob), std::string("--open \"D:\\Home\\bob\\notes.txt\" -v"));
    COMPARE(local_in("--data=%localappdata%\\App %USERPROFILE%", bob),
            std::string("--data=D:\\Home\\bob\\AppData\\Local\\App D:\\Home\\bob"));
    // A variable of the user's own, a lone '%', a token cut short: as typed.
    COMPARE(local_in("--tmp %TEMP% --pct 50% %USERPROFILE", bob), std::string("--tmp %TEMP% --pct 50% %USERPROFILE"));
    COMPARE(local_in("", bob), std::string(""));
}

DIL_TEST(BackupParams, there_and_back_is_what_was_typed)
{
    using wz::backup::local_in;
    using wz::backup::portable_in;
    for (const char* typed : { "--open \"C:\\Users\\ann\\notes.txt\"", "--profile=C:\\Users\\ann\\AppData\\Roaming\\p",
                               "-x -y", "--tmp %TEMP%", "" })
        COMPARE(local_in(portable_in(typed, ann()), ann()), std::string(typed));
}
