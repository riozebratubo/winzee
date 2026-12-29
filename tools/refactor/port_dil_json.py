"""The backup file read by DIL's JSON parser (dil::json) instead of the small
reader backup_json.h had of its own. Run once from the app's root:

    python tools/refactor/port_dil_json.py            (Winzee)
    python tools/refactor/port_dil_json.py --maczee   (from Maczee's root)

What reads the file (`Json`, its get(), the fields) stays as it was: the
parsed dil::json::Value is copied into it, so nothing that reads a backup
changes. What changes is what is taken for JSON -- DIL's parser is strict
(RFC 8259):

- a string that is not valid UTF-8, a control character written raw in one,
  a \\u escape of half a surrogate pair, an escape JSON has not got, a number
  with leading zeros: refused, where they were let through;
- a key said twice: the last one counts (it was the first);
- why a file was refused is known (line, column, what), and logged.

Nesting stops at 16 levels, as before. The writer is unchanged.
"""
import os
import sys

sys.path.insert(0, os.path.dirname(__file__))
from rep import F

MAC = '--maczee' in sys.argv
NS = 'mz' if MAC else 'wz'

READER = '''// ---- the file read: DIL's parser (dil/json), strict JSON and nothing else --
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

'''

if not MAC:
    f = F('shell/src/backup_json.h')
    a = f.s.index('struct Reader\n')
    b = f.s.index('inline void quote(std::string& j, const std::string& s)')
    assert f.s.count('struct Reader\n') == 1
    f.s = f.s[:a] + READER + f.s[b:]
    f.sub('''// backup.cpp's JSON reader and writer, and the pieces of its path handling
// that need nothing of Windows' or DIL's: moved here unchanged from
// backup.cpp so tests/ compiles and checks them (ASan, mutation
// testing) without the shell around them. backup.cpp is their one user.
#pragma once
''', '''// backup.cpp's JSON value and writer, and the pieces of its path handling
// that need nothing of Windows' or of DIL's runtime: here so tests/ compiles
// and checks them (ASan, mutation testing) without the shell around them.
// backup.cpp is their one user. The file is read by DIL's JSON parser
// (dil/json: one translation unit, no runtime under it).
#pragma once

#include "dil/json/dil_json.h"
''')
    f.sub('// ---- a small JSON reader and writer: what the file holds, nothing more',
          '// ---- a small JSON value and writer: what the file holds, nothing more')
    f.save()

    f = F('shell/src/backup.cpp')
    f.sub('''    Reader r{ text };
    root = r.value();
    // Nothing after it but spaces: two backups run together, or a backup with
    // something else after it, read as the first object alone and passed.
    r.ws();
    if (r.p != text.size())
        r.bad = true;
    if (r.bad || root.type != Json::Obj || !root.get("winzee"))
        return tr("it is not a Winzee backup");
''', '''    // One JSON value and nothing after it but spaces (two backups run
    // together are refused), by DIL's parser: backup_json.h read_json.
    std::string why;
    const bool  read = read_json(text, root, &why);
    if (!read)
        dil::log_info("winzee", "backup: the file is not JSON (%s)", why.c_str());
    if (!read || root.type != Json::Obj || !root.get("winzee"))
        return tr("it is not a Winzee backup");
''')
    f.save()

    f = F('tests/backup_summary_test.cpp')
    f.sub('using wz::backup::Reader;\n', '')
    f.sub('''    Reader r{ text };
    const Json root = r.value();
    return summarize(root);''', '''    Json root;
    wz::backup::read_json(text, root);
    return summarize(root);''')
    f.save()

    f = F('tests/CMakeLists.txt')
    f.sub('''dil_add_test(backup_json_test
    SOURCES  backup_json_test.cpp
''', '''dil_add_test(backup_json_test
    SOURCES  backup_json_test.cpp "${DIL_ROOT}/json/dil_json.cpp"
''')
    f.sub('''dil_add_test(backup_summary_test
    SOURCES  backup_summary_test.cpp
''', '''dil_add_test(backup_summary_test
    SOURCES  backup_summary_test.cpp "${DIL_ROOT}/json/dil_json.cpp"
''')
    f.save()

    f = F('tests/backup_json_test.cpp')
    f.sub('using wz::backup::Reader;\n', '')
    f.sub('''// A whole text read as import_from() reads it: one value, and nothing after
// it but spaces.
bool read(const std::string& text, Json& out)
{
    Reader r{ text };
    out = r.value();
    r.ws();
    return !r.bad && r.p == text.size();
}
''', '''// A whole text read as import_from() reads it: one value, and nothing after
// it but spaces.
bool read(const std::string& text, Json& out)
{
    return wz::backup::read_json(text, out);
}
''')
    f.between('DIL_TEST(BackupReader, a_surrogate_on_its_own_is_replaced)', '''    COMPARE(v.s, std::string("\\xEF\\xBF\\xBD" "A"));''',
              '''DIL_TEST(BackupReader, half_a_surrogate_pair_is_refused)
{
    Json v;
    VERIFY(!read(R"("\\ud83d")", v));
    VERIFY(!read(R"("\\ude00x")", v));
    VERIFY(!read(R"("\\ud83d\\u0041")", v));
''')
    f.sub('''DIL_TEST(BackupReader, what_is_broken_is_said)
{
    Json v;
    VERIFY(!read("", v));
''', '''DIL_TEST(BackupReader, strict_json_only)
{
    Json v;
    VERIFY(!read("\\"\\xC3\\x28\\"", v));          // not UTF-8
    VERIFY(!read("\\"\\xED\\xA0\\x80\\"", v));      // a surrogate written as UTF-8
    VERIFY(!read("\\"a\\tb\\"", v));              // a control character written raw
    VERIFY(!read(R"("\\q")", v));                // an escape JSON has not got
    VERIFY(!read("01", v));                     // a leading zero
    VERIFY(!read("[1, 2,]", v));                // a comma with nothing after it
    VERIFY(!read("{ \\"a\\": 1 } // why", v));    // a comment
    VERIFY(read("\\xEF\\xBB\\xBF{}", v));          // a byte order mark, as Notepad saves one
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
    VERIFY(!wz::backup::read_json("{ \\"a\\": 1\\n  \\"b\\": 2 }", v, &why));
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
''')
    f.sub('''    VERIFY(read(std::string(10, '[') + std::string(10, ']'), v));
    // Past what any backup holds: refused, not followed down the stack.
    VERIFY(!read(std::string(200, '[') + std::string(200, ']'), v));''',
          '''    VERIFY(read(std::string(10, '[') + std::string(10, ']'), v));
    VERIFY(read(std::string(16, '[') + std::string(16, ']'), v));
    // Past what any backup holds: refused, not followed down the stack.
    VERIFY(!read(std::string(17, '[') + std::string(17, ']'), v));
    VERIFY(!read(std::string(200, '[') + std::string(200, ']'), v));''')
    f.save()
else:
    f = F('src/backup.cpp')
    a = f.s.index('struct Reader\n')
    b = f.s.index('void quote(std::string& j, const std::string& s)')
    # (quote may be declared `inline` or not: back to its line's start)
    b = f.s.rfind('\n', 0, b) + 1
    assert f.s.count('struct Reader\n') == 1
    f.s = f.s[:a] + READER + f.s[b:]
    f.sub('''    Reader r{ text };
    root = r.value();
    // Nothing after it but blanks: a file cut short and joined to another,
    // or two backups pasted into one, was read up to its first object's end.
    r.ws();
    if (r.p != text.size())
        r.bad = true;
    if (r.bad || root.type != Json::Obj || !root.get("maczee"))
        return tr("it is not a Maczee backup");
''', '''    // One JSON value and nothing after it but blanks (two backups pasted
    // into one are refused), by DIL's parser: read_json above.
    std::string not_json;
    const bool  read = read_json(text, root, &not_json);
    if (!read)
        dil::log_info("maczee", "backup: the file is not JSON (%s)", not_json.c_str());
    if (!read || root.type != Json::Obj || !root.get("maczee"))
        return tr("it is not a Maczee backup");
''')
    f.sub('''#include "dil/runtime/dil_after.h"   // dil::post
''', '''#include "dil/json/dil_json.h"       // the backup file's reader (read_json)
#include "dil/runtime/dil_after.h"   // dil::post
''')
    assert 'Reader' not in f.s.replace('read_json', ''), 'a use of the old reader is left'
    f.save()
print('done')
