#include "src/engine/fuzzy.h"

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

bool is_mark(wchar_t c) { return c >= 0x0300 && c <= 0x036F; }

// `len` code units of `src` (one character: a surrogate pair is two),
// decomposed, its marks dropped and lower-cased, appended to `out`.
void fold_into(const wchar_t* src, int len, std::wstring& out)
{
    wchar_t buf[16];
    int     n = ::FoldStringW(MAP_COMPOSITE, src, len, buf, (int)(sizeof buf / sizeof buf[0]));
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

int score(const std::wstring& name, const std::vector<bool>& starts, const std::wstring& needle, bool partial)
{
    if (needle.empty())
        return 1;
    auto start_at = [&](size_t i) { return i < starts.size() && starts[i]; };
    // Held as written: the best place it is held at.
    int    best = 0;
    size_t at   = name.find(needle);
    // A query of one letter counts only at the start of the name or of one
    // of its words, as each one-letter word of a longer query does (below):
    // held anywhere, "a" matched nearly every app. Its
    // letters-in-order pass needs a word start too (kStrictLen).
    const bool one = needle.size() == 1;
    while (at != std::wstring::npos)
    {
        if (one && at != 0 && !start_at(at))
        {
            at = name.find(needle, at + 1);
            continue;
        }
        int sc = 10000;
        if (at == 0)
            sc += needle.size() == name.size() ? 4000 : 2000;
        else if (start_at(at))
            sc += 1000;
        sc -= (int)std::min<size_t>(at, 200) * 3;
        sc -= (int)std::min<size_t>(name.size() - needle.size(), 300);
        best = std::max(best, sc);
        at   = name.find(needle, at + 1);
    }
    if (best > 0)
        return best;
    // Several words, each held as written somewhere, in any order: "studio
    // visual" finds Visual Studio, "visual " (a space typed after) still
    // finds it. Scored just under the "anywhere" range
    // (9000..9099, match_kind 1; "anywhere" goes down to 9100), by its
    // weakest word: under the query held as one piece, however far into a
    // long name that is, over its letters merely in order.
    if (needle.find(L' ') != std::wstring::npos)
    {
        int    weakest = INT_MAX, words = 0;
        size_t from    = 0;
        while (from < needle.size())
        {
            const size_t a = needle.find_first_not_of(L' ', from);
            if (a == std::wstring::npos)
                break;
            const size_t       b    = needle.find(L' ', a);
            const std::wstring word = needle.substr(a, b == std::wstring::npos ? std::wstring::npos : b - a);
            int                w    = score(name, starts, word, false);
            // A word of one letter counts only at the start of one of the
            // name's words ("visual s": Studio's s): held anywhere, nearly
            // every name has it, and "v s" ranked nearly every app as a match.
            // Over 10000 is the name's start or a word's
            // (the ranges in match_kind).
            if (word.size() == 1 && w <= 10000)
                w = 0;
            if (w <= 0)
            {
                weakest = 0;
                break;
            }
            weakest = std::min(weakest, w);
            ++words;
            from = b == std::wstring::npos ? needle.size() : b;
        }
        if (words > 0 && weakest > 0)
            return 9000 + std::clamp((weakest - 9100) / 50, 0, 99);
    }
    if (!partial)
        return 0;
    // Its letters in order: side by side and at word starts count most --
    // the best placing of them, not the leftmost (which took "vsc"'s s from
    // "Visual" rather than "Studio" and lost the word-start points). A small
    // dynamic program: cur[i] the best score with the needle's letter k at
    // name[i] (kNone: it cannot be there).
    //
    // Letters skipped between two matched ones cost kGap each, and letters
    // before the first kLead each (up to kLeadMax): without that every
    // scattered placing scored the same as a tight one, and a short query
    // matched nearly every long name alike. A query of
    // up to kStrictLen letters must also start at a word start ("np"
    // scattered through "Snipping Tool" no more); its later letters may land
    // anywhere, paying for the gap, a word start scoring more ("ps" finds
    // "Windows PowerShell" first, and "Photoshop" too -- with word starts
    // only for every letter it did not). Longer ones may start anywhere.
    const size_t n = name.size(), m = needle.size();
    if (m > n)
        return 0;
    constexpr int    kNone      = INT_MIN / 4;
    constexpr int    kGap       = 2;
    constexpr int    kLead      = 1;
    constexpr size_t kLeadMax   = 20;
    constexpr size_t kStrictLen = 2;
    const bool       strict     = m <= kStrictLen;
    // The two rows kept from call to call, per thread: two were allocated for
    // every app at every key typed. (The words-in-any-order
    // pass above calls this with `partial` off, which returns before here:
    // never in use twice at once.)
    thread_local std::vector<int> prev, cur;
    prev.assign(n, kNone);
    cur.assign(n, kNone);
    for (size_t k = 0; k < m; ++k)
    {
        // The best of prev[j] + kGap * j for j <= i - 2: a gapped step from j
        // to i scores prev[j] - kGap * (i - j - 1), the same less kGap * (i - 1).
        int best_before = kNone;
        for (size_t i = 0; i < n; ++i)
        {
            cur[i] = kNone;
            if (k > 0 && i >= 2 && prev[i - 2] != kNone)
                best_before = std::max(best_before, prev[i - 2] + kGap * (int)(i - 2));
            if (name[i] != needle[k])
                continue;
            const bool ws   = start_at(i);
            const int  here = 10 + (ws ? 15 : 0);
            if (k == 0)
            {
                if (!strict || ws)
                    cur[i] = here - kLead * (int)std::min(i, kLeadMax);
            }
            else
            {
                int from = kNone;
                if (i >= 1 && prev[i - 1] != kNone)
                    from = prev[i - 1] + 20;
                if (best_before != kNone)
                    from = std::max(from, best_before - kGap * (int)(i - 1));
                if (from != kNone)
                    cur[i] = from + here;
            }
        }
        std::swap(prev, cur);
    }
    const int sc = *std::max_element(prev.begin(), prev.end());
    // Kept positive (0 is "no match"), far below any held-as-written score.
    return sc == kNone ? 0 : std::max(1, sc + 200);
}

} // namespace

std::wstring fold(const std::wstring& s)
{
    if (s.empty())
        return s;
    // Decomposed (é -> e + U+0301), the marks dropped, then lower case.
    int          n = ::FoldStringW(MAP_COMPOSITE, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring d((size_t)std::max(n, 0), L'\0');
    if (n <= 0 || ::FoldStringW(MAP_COMPOSITE, s.c_str(), (int)s.size(), d.data(), n) <= 0)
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
    return score(name.text, name.starts, needle, partial);
}

int match_score(const std::wstring& name, const std::wstring& needle, bool partial)
{
    // Word starts as the folded text shows them (no capitals left).
    std::vector<bool> starts(name.size());
    for (size_t i = 0; i < name.size(); ++i)
        starts[i] = word_start(name, i);
    return score(name, starts, needle, partial);
}

} // namespace engine
} // namespace wz
