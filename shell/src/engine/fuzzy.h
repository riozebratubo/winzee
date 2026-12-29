// Name matching for the apps menu's search: without case or accents, the
// whole name before its start before a word's start before anywhere, and --
// when `partial` (winzoo's appMenuSearchFuzzy) -- the letters in order
// ("vsc" in "Visual Studio Code"). Plain Win32, no DIL.
//
// The scoring is DIL's shared engine (dil/search, Options::launcher()), the
// one Filo's and Maczee's searches run on; the folding is Windows' own.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace wz {
namespace engine {

// Lower case, accents dropped, full-width letters made plain ("Ação" ->
// "acao").
std::wstring fold(const std::wstring& s);

// A name folded once (kept with the app list), with where its words start --
// found on the name as written, so "VisualStudio" and "VSCode" have theirs
// (the folded text has no capitals left to tell).
struct FoldedName
{
    std::wstring      text;     // fold() of the name
    std::vector<bool> starts;   // per character of `text`: a word starts there
    uint64_t          chars = 0;   // char_mask(text): which characters it has
};

// The characters a text has, roughly: a bit for each (several share one past
// the ASCII letters and digits). A needle whose mask has a bit the name's
// lacks cannot be in it, even letter by letter.
uint64_t char_mask(const std::wstring& s);
FoldedName fold_name(const std::wstring& s);

// 0: no match; higher is better. The needle already folded.
int match_score(const FoldedName& name, const std::wstring& needle, bool partial);
// The same for a name folded with fold(): word starts only where a non-letter
// or a digit run gives them.
int match_score(const std::wstring& name, const std::wstring& needle, bool partial);

// How a score matched, coarsely: 4 the whole name, 3 the name's start, 2 a
// word's start, 1 anywhere in it, 0 its letters in order (`partial`). Within
// one kind the score only tells a shorter name or an earlier place from
// another -- little enough that how much an app is used may decide between
// them (apps.cpp), which it must not across kinds.
int match_kind(int score);

} // namespace engine
} // namespace wz
