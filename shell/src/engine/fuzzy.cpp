#include "src/engine/fuzzy.h"

#include "dil/search/dil_search.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <climits>

namespace wz {
namespace engine {

namespace {

bool alnum(wchar_t c) { return ::IsCharAlphaNumericW(c) != FALSE; }
bool upper(wchar_t c) { return ::IsCharUpperW(c) != FALSE; }
bool lower(wchar_t c) { return ::IsCharLowerW(c) != FALSE; }

// Whether a word starts at s[i]: after a non-letter, at a lower -> upper step
// ("visualStudio"), at the last capital of a run that a lower-case letter
// follows ("VSCode": the C), and where digits begin or end. Meaningful only
// on the name as written: folded, every letter is lower case.
bool word_start(const std::wstring& s, size_t i)
{
    if (i == 0)
        return true;
    wchar_t a = s[i - 1], b = s[i];
    if (!alnum(a))
        return alnum(b);
    if (lower(a) && upper(b))
        return true;
    if (upper(a) && upper(b) && i + 1 < s.size() && lower(s[i + 1]))
        return true;
    return (iswdigit(a) != 0) != (iswdigit(b) != 0);
}

// The combining diacritics (their blocks: plain accents, not the vowel signs
// of the scripts that write vowels as marks, which tell words apart). Only
// U+0300..U+036F were dropped: the extended and supplementary blocks' marks
// were kept, and a name with one was not found without it (from Maczee).
bool is_mark(wchar_t c)
{
    return (c >= 0x0300 && c <= 0x036F) || (c >= 0x1AB0 && c <= 0x1AFF) || (c >= 0x1DC0 && c <= 0x1DFF) ||
           (c >= 0x20D0 && c <= 0x20FF) || (c >= 0xFE20 && c <= 0xFE2F);
}

// Decomposed (an accented e -> e + U+0301), and the compatibility forms made
// plain: a full-width name is found by plain letters, as a search types them.
// (Lower-cased only, it was found by full-width letters alone.)
constexpr DWORD kFold = MAP_COMPOSITE | MAP_FOLDCZONE;

// `len` code units of `src` (one character: a surrogate pair is two),
// decomposed, its marks dropped and lower-cased, appended to `out`.
void fold_into(const wchar_t* src, int len, std::wstring& out)
{
    wchar_t buf[16];
    int     n = ::FoldStringW(kFold, src, len, buf, (int)(sizeof buf / sizeof buf[0]));
    const wchar_t* d = buf;
    if (n <= 0)
    {
        d = src;
        n = len;
    }
    const size_t from = out.size();
    for (int k = 0; k < n; ++k)
        if (!is_mark(d[k]))
            out.push_back(d[k]);
    if (out.size() > from)
        ::CharLowerBuffW(out.data() + from, (DWORD)(out.size() - from));
}

// The menu's rules, of DIL's shared engine (dil/search): the name's start
// before a word's start before anywhere, the query's words in any order, one
// letter only at a word's start, and -- when `partial` -- its letters in
// order, a query of up to two beginning at a word's start, always scored
// under a query held as written.
const dil::search::Options kSearch = dil::search::Options::launcher();

int score(const std::wstring& name, const std::vector<bool>& starts, uint64_t chars, const std::wstring& needle,
          bool partial)
{
    dil::search::Folded<wchar_t> n;
    n.text   = name.data();
    n.length = (int)name.size();
    n.starts = &starts;
    n.mask   = chars;
    return dil::search::score(n, needle.data(), (int)needle.size(), partial, kSearch);
}

} // namespace

uint64_t char_mask(const std::wstring& s) { return dil::search::letter_mask(s.data(), s.size()); }

std::wstring fold(const std::wstring& s)
{
    if (s.empty())
        return s;
    // Decomposed (é -> e + U+0301), the marks dropped, then lower case.
    int          n = ::FoldStringW(kFold, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring d((size_t)std::max(n, 0), L'\0');
    if (n <= 0 || ::FoldStringW(kFold, s.c_str(), (int)s.size(), d.data(), n) <= 0)
        d = s;
    std::wstring out;
    out.reserve(d.size());
    for (wchar_t c : d)
        if (!is_mark(c))
            out.push_back(c);
    ::CharLowerBuffW(out.data(), (DWORD)out.size());
    return out;
}

FoldedName fold_name(const std::wstring& s)
{
    // Character by character, so each folded character knows whether a word
    // starts at the character it came from -- judged on the name as written,
    // where its capitals still are.
    FoldedName f;
    f.text.reserve(s.size());
    f.starts.reserve(s.size());
    for (size_t i = 0; i < s.size();)
    {
        const int    len   = (IS_HIGH_SURROGATE(s[i]) && i + 1 < s.size() && IS_LOW_SURROGATE(s[i + 1])) ? 2 : 1;
        const bool   start = word_start(s, i);
        const size_t from  = f.text.size();
        fold_into(s.data() + i, len, f.text);
        for (size_t k = from; k < f.text.size(); ++k)
            f.starts.push_back(k == from && start);
        i += (size_t)len;
    }
    f.chars = char_mask(f.text);
    return f;
}

int match_kind(int sc)
{
    // score()'s ranges, held as written: the whole name 14000; its start
    // 12000 less the letters left over (at most 300); a word's start 11000
    // less 3 a place (at most 600) and the letters left over; anywhere 10000
    // less the same (down to 9100); its words in any order 9000..9099. Letters in order stay
    // in the hundreds.
    return sc >= 14000 ? 4 : sc >= 11700 ? 3 : sc >= 10100 ? 2 : sc >= 9000 ? 1 : 0;
}

int match_score(const FoldedName& name, const std::wstring& needle, bool partial)
{
    return score(name.text, name.starts, name.chars, needle, partial);
}

int match_score(const std::wstring& name, const std::wstring& needle, bool partial)
{
    // Word starts as the folded text shows them (no capitals left).
    std::vector<bool> starts(name.size());
    for (size_t i = 0; i < name.size(); ++i)
        starts[i] = word_start(name, i);
    return score(name, starts, char_mask(name), needle, partial);
}

} // namespace engine
} // namespace wz
