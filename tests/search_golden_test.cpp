// The apps menu's search (shell/src/engine/fuzzy.cpp) held to what it was:
// every score over a made corpus of names and needles -- held as written,
// words in any order, letters in order, one letter, both ways a name is
// folded -- put into one number, compared with the number the code gave
// before its engine became DIL's shared one (dil/search). A change of any
// score moves it.
//
// When a change of behaviour is meant: run the test, read the number it
// prints, and put it here with a word on what changed.

#include "dil/test/dil_test.h"

#include "src/engine/fuzzy.h"

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

using wz::engine::fold;
using wz::engine::fold_name;
using wz::engine::FoldedName;
using wz::engine::match_kind;
using wz::engine::match_score;

namespace {

struct Rng
{
    uint64_t s = 0x9E3779B97F4A7C15ull;
    uint32_t next()
    {
        s ^= s << 13;
        s ^= s >> 7;
        s ^= s << 17;
        return (uint32_t)(s >> 16);
    }
    int upto(int n) { return (int)(next() % (uint32_t)n); }   // 0 .. n-1
};

struct Hash
{
    uint64_t h = 1469598103934665603ull;
    void     add(int v)
    {
        for (int k = 0; k < 4; ++k)
        {
            h ^= (uint8_t)(v >> (k * 8));
            h *= 1099511628211ull;
        }
    }
};

const wchar_t* const kWords[] = { L"Visual", L"Studio", L"Code", L"VSCode", L"Notepad", L"Windows", L"PowerShell",
                                  L"Photoshop", L"Snipping", L"Tool", L"Task", L"Manager", L"Paint", L"3D", L"Word",
                                  L"Excel", L"365", L"a", L"x", L"My", L"Configura\u00E7\u00F5es", L"A\u00E7\u00E3o",
                                  L"Caf\u00E9", L"\u00DCber", L"\uFF21\uFF22\uFF23", L"visualStudio", L"7zip", L"Git",
                                  L"Bash", L"Terminal", L"Edge", L"x64" };
const wchar_t* const kSeps[]  = { L" ", L" ", L" ", L"", L"-", L" - ", L".", L" (", L") " };

std::wstring a_name(Rng& r, int words)
{
    std::wstring s;
    for (int i = 0; i < words; ++i)
    {
        if (i)
            s += kSeps[r.upto((int)(sizeof kSeps / sizeof kSeps[0]))];
        s += kWords[r.upto((int)(sizeof kWords / sizeof kWords[0]))];
    }
    return s;
}

// A needle for the folded `name`: a piece of it, words of it in another
// order, some of its letters in order, one letter, or letters of no relation.
std::wstring a_needle(Rng& r, const std::wstring& name)
{
    const int    how = r.upto(10);
    const int    n   = (int)name.size();
    std::wstring s;
    if (how < 3 && n > 0)
    {
        const int from = r.upto(n), len = 1 + r.upto(6);
        s = name.substr((size_t)from, (size_t)len);
    }
    else if (how < 5 && n > 0)
    {
        for (int i = r.upto(3); i < n && s.size() < 7; i += 1 + r.upto(4))
            s += name[(size_t)i];
    }
    else if (how < 7 && n > 0)
    {
        // Two or three pieces, a space between: words in any order.
        for (int k = 2 + r.upto(2); k > 0; --k)
        {
            const int from = r.upto(n), len = 1 + r.upto(4);
            s += name.substr((size_t)from, (size_t)len);
            if (k > 1)
                s += L' ';
        }
        if (r.upto(4) == 0)
            s += L' ';   // a space typed after
    }
    else if (how == 7 && n > 0)
        s = name.substr((size_t)r.upto(n), 1);   // one letter
    else if (how == 8)
        s = name;   // the whole name
    else
        for (int i = 1 + r.upto(4); i > 0; --i)
            s += (wchar_t)(L'a' + r.upto(26));
    return s;
}

void fold_in(Hash& h, const std::wstring& written, const std::wstring& needle)
{
    const FoldedName   name  = fold_name(written);
    const std::wstring plain = fold(written);
    for (int partial = 0; partial < 2; ++partial)
    {
        const int a = match_score(name, needle, partial != 0);
        const int b = match_score(plain, needle, partial != 0);
        h.add(a);
        h.add(match_kind(a));
        h.add(b);
    }
}

} // namespace

DIL_TEST(SearchGolden, every_score_over_the_corpus_is_what_it_was)
{
    Rng  r;
    Hash h;
    int  pairs = 0;
    for (int i = 0; i < 40000; ++i)
    {
        const std::wstring written = a_name(r, 1 + r.upto(4));
        const std::wstring folded  = fold(written);
        for (int c : folded)
            h.add(c);   // the folding too
        for (int k = 0; k < 4; ++k, ++pairs)
            fold_in(h, written, a_needle(r, folded));
    }
    // Long names and long queries.
    for (int i = 0; i < 60; ++i)
    {
        const std::wstring written = a_name(r, 80 + r.upto(60));
        const std::wstring folded  = fold(written);
        for (int k = 0; k < 6; ++k, ++pairs)
            fold_in(h, written, a_needle(r, folded));
        fold_in(h, written, folded.substr(0, folded.size() / 2) + folded.substr(folded.size() / 2 + 3));
    }
    fold_in(h, L"Notepad", L"");
    fold_in(h, L"", L"a");
    const unsigned long long got = h.h;
    std::printf("search corpus: %d pairs, 0x%016llxull\n", pairs + 62, got);
    // 2026-12-29: fuzzy.cpp's own engine, before dil/search.
    COMPARE(got, 0x2fc4f66620d5c820ull);
}
