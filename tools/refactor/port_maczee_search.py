"""What Maczee's search (src/engine/fuzzy.cpp) has that Winzee's had not, brought over.
Run once from Winzee's root:

    python tools/refactor/port_maczee_search.py

- A needle with a letter the name has not got is refused before the
  letters-in-order pass (char_mask).
- The combining marks of the later blocks are dropped too.
- Full-width letters are made plain (MAP_FOLDCZONE).
- A letters-in-order score stays under the held-as-written ranges however
  long the query.
"""
import os
import sys

sys.path.insert(0, os.path.dirname(__file__))
from rep import F

f = F('shell/src/engine/fuzzy.cpp')
f.sub('''bool is_mark(wchar_t c) { return c >= 0x0300 && c <= 0x036F; }
''', '''// The combining diacritics (their blocks: plain accents, not the vowel signs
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
''')
f.sub('::FoldStringW(MAP_COMPOSITE, src, len, buf,', '::FoldStringW(kFold, src, len, buf,')
f.sub('''int score(const std::wstring& name, const std::vector<bool>& starts, const std::wstring& needle, bool partial)
{''', '''int score(const std::wstring& name, const std::vector<bool>& starts, uint64_t chars, const std::wstring& needle,
          bool partial)
{''')
f.sub('score(name, starts, word, false);', 'score(name, starts, chars, word, false);')
f.sub('''    if (m > n)
        return 0;
    constexpr int    kNone ''', '''    if (m > n || (char_mask(needle) & ~chars) != 0)
        return 0;   // too long, or a letter the name has not got
    constexpr int    kNone ''')
f.sub('''    // Kept positive (0 is "no match"), far below any held-as-written score.
    return sc == kNone ? 0 : std::max(1, sc + 200);
}

} // namespace
''', '''    // Kept positive (0 is "no match"), and below every held-as-written score
    // however long the query: a long one (45 a letter at most) went past
    // 9000 and was taken for its words in any order (match_kind 1).
    return sc == kNone ? 0 : std::clamp(sc + 200, 1, 8999);
}

} // namespace

uint64_t char_mask(const std::wstring& s)
{
    uint64_t m = 0;
    for (wchar_t c : s)
    {
        unsigned bit;
        if (c >= L'a' && c <= L'z')
            bit = (unsigned)(c - L'a');
        else if (c >= L'0' && c <= L'9')
            bit = 26 + (unsigned)(c - L'0');
        else
            bit = 36 + (unsigned)c % 28;
        m |= 1ull << bit;
    }
    return m;
}
''')
f.suball('::FoldStringW(MAP_COMPOSITE, s.c_str(), (int)s.size(),', '::FoldStringW(kFold, s.c_str(), (int)s.size(),', 2)
f.sub('''        i += (size_t)len;
    }
    return f;''', '''        i += (size_t)len;
    }
    f.chars = char_mask(f.text);
    return f;''')
f.sub('return score(name.text, name.starts, needle, partial);',
      'return score(name.text, name.starts, name.chars, needle, partial);')
f.sub('return score(name, starts, needle, partial);', 'return score(name, starts, char_mask(name), needle, partial);')
f.save()

f = F('shell/src/engine/fuzzy.h')
f.sub('''// Lower case, accents dropped ("A\u00e7\u00e3o" -> "acao").''',
      '''// Lower case, accents dropped, full-width letters made plain ("A\u00e7\u00e3o" ->
// "acao").''')
f.sub('''    std::vector<bool> starts;   // per character of `text`: a word starts there
};''', '''    std::vector<bool> starts;   // per character of `text`: a word starts there
    uint64_t          chars = 0;   // char_mask(text): which characters it has
};

// The characters a text has, roughly: a bit for each (several share one past
// the ASCII letters and digits). A needle whose mask has a bit the name's
// lacks cannot be in it, even letter by letter.
uint64_t char_mask(const std::wstring& s);''')
f.sub('#include <string>', '#include <cstdint>\n#include <string>')
f.save()

f = F('tests/fuzzy_test.cpp')
f.s = f.s.rstrip('\n') + '''

DIL_TEST(Fold, full_width_letters_are_plain)
{
    VERIFY(fold(L"\\uFF21\\uFF22\\uFF23") == L"abc");
    COMPARE(kind(L"\\uFF21\\uFF22\\uFF23 Tool", L"abc"), 3);
}

DIL_TEST(Fold, marks_of_the_later_blocks_are_dropped)
{
    VERIFY(fold(L"a\\u1DC4b") == L"ab");   // a mark of the supplement block
}

DIL_TEST(Match, a_letter_the_name_lacks_is_no_match)
{
    COMPARE(score(L"Visual Studio Code", L"vsx"), 0);
    VERIFY(score(L"Visual Studio Code", L"vso") > 0);
}

DIL_TEST(Match, a_long_query_in_order_stays_letters_in_order)
{
    // Every letter at a word's start and beside the one before, the most a
    // letter scores, with one gap so the name does not hold it as written.
    std::wstring half, name, needle;
    for (int i = 0; i < 150; ++i)
        half += L"A1";
    name   = half + L"zz" + half;
    needle = half + half;
    const int sc = match_score(fold_name(name), fold(needle), true);
    VERIFY(sc > 0);
    COMPARE(match_kind(sc), 0);
}
'''
f.save()
