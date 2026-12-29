// The apps menu's search (shell/src/engine/fuzzy.cpp): names folded (no case,
// no accents) and scored -- the whole name before its start before a word's
// start before anywhere, and the letters in order when `partial` is on.
// Plain Win32 (FoldString, CharLower): no DIL runtime.

#include "dil/test/dil_test.h"

#include "src/engine/fuzzy.h"

#include <string>

using wz::engine::fold;
using wz::engine::fold_name;
using wz::engine::FoldedName;
using wz::engine::match_kind;
using wz::engine::match_score;

namespace {

// The kind of match of a needle (as typed) on a name (as listed).
int kind(const wchar_t* name, const wchar_t* needle, bool partial = true)
{
    return match_kind(match_score(fold_name(name), fold(needle), partial));
}

int score(const wchar_t* name, const wchar_t* needle, bool partial = true)
{
    return match_score(fold_name(name), fold(needle), partial);
}

} // namespace

DIL_TEST(Fold, lower_case_without_accents)
{
    VERIFY(fold(L"A\u00E7\u00E3o") == L"acao");       // "Acao" with a cedilla and a tilde
    VERIFY(fold(L"CAF\u00C9") == L"cafe");
    VERIFY(fold(L"Visual Studio") == L"visual studio");
    VERIFY(fold(L"").empty());
}

DIL_TEST(Fold, a_name_keeps_where_its_words_start)
{
    const FoldedName f = fold_name(L"VisualStudio Code2");
    VERIFY(f.text == L"visualstudio code2");
    COMPARE(f.starts.size(), f.text.size());
    COMPARE((bool)f.starts[0], true);     // V
    COMPARE((bool)f.starts[1], false);
    COMPARE((bool)f.starts[6], true);     // the S of Studio: a capital after a small letter
    COMPARE((bool)f.starts[12], false);   // the space
    COMPARE((bool)f.starts[13], true);    // C, after the space
    COMPARE((bool)f.starts[17], true);    // 2: a digit after a letter
}

DIL_TEST(Match, the_kinds_in_their_order)
{
    COMPARE(kind(L"Notepad", L"notepad"), 4);              // the whole name
    COMPARE(kind(L"Notepad", L"note"), 3);                 // its start
    COMPARE(kind(L"Visual Studio Code", L"studio"), 2);    // a word's start
    COMPARE(kind(L"Notepad", L"pad"), 1);                  // anywhere in it
    COMPARE(kind(L"Visual Studio Code", L"vsc"), 0);       // its letters in order
    VERIFY(score(L"Visual Studio Code", L"vsc") > 0);
}

DIL_TEST(Match, a_better_kind_scores_higher)
{
    VERIFY(score(L"Notepad", L"notepad") > score(L"Notepad", L"note"));
    VERIFY(score(L"Notepad", L"note") > score(L"Visual Studio Code", L"studio"));
    VERIFY(score(L"Visual Studio Code", L"studio") > score(L"Notepad", L"pad"));
    VERIFY(score(L"Notepad", L"pad") > score(L"Visual Studio Code", L"vsc"));
}

DIL_TEST(Match, nothing_in_common_is_no_match)
{
    COMPARE(score(L"Notepad", L"xyz"), 0);
    COMPARE(score(L"Notepad", L"notepads"), 0);   // longer than the name
}

DIL_TEST(Match, letters_in_order_only_when_asked)
{
    VERIFY(score(L"Visual Studio Code", L"vsc", true) > 0);
    COMPARE(score(L"Visual Studio Code", L"vsc", false), 0);
}

DIL_TEST(Match, without_case_or_accents_both_ways)
{
    COMPARE(kind(L"Configura\u00E7\u00F5es", L"configuracoes"), 4);
    COMPARE(kind(L"Configuracoes", L"CONFIGURA\u00C7\u00D5ES"), 4);
}

DIL_TEST(Match, one_letter_only_at_a_words_start)
{
    COMPARE(kind(L"Notepad", L"n"), 3);
    COMPARE(score(L"Notepad", L"o"), 0);          // inside a word: not what one letter means
    VERIFY(score(L"Visual Studio", L"s") > 0);    // Studio's
}

DIL_TEST(Match, a_shorter_name_wins_within_a_kind)
{
    // Both start with it: the name with less after it comes first.
    VERIFY(score(L"Code", L"co") > score(L"Code Editor Deluxe", L"co"));
    // Both hold it at a word's start: the earlier place comes first.
    VERIFY(score(L"My Code", L"code") > score(L"My Own Little Code", L"code"));
}

DIL_TEST(Match, several_words_in_any_order)
{
    // Not as typed anywhere in the name, but each word is in it.
    VERIFY(score(L"Visual Studio Code", L"stu vis", false) > 0);
    COMPARE(kind(L"Visual Studio Code", L"stu vis", false), 1);
    // One word that is nowhere: no match.
    COMPARE(score(L"Visual Studio Code", L"stu xyz", false), 0);
}

DIL_TEST(Fold, full_width_letters_are_plain)
{
    VERIFY(fold(L"\uFF21\uFF22\uFF23") == L"abc");
    COMPARE(kind(L"\uFF21\uFF22\uFF23 Tool", L"abc"), 3);
}

DIL_TEST(Fold, marks_of_the_later_blocks_are_dropped)
{
    VERIFY(fold(L"a\u1DC4b") == L"ab");   // a mark of the supplement block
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
