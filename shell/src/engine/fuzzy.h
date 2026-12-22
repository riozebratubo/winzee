// Name matching for the apps menu's search: without case or accents, the
// whole name before its start before a word's start before anywhere, and --
// when `partial` (winzoo's appMenuSearchFuzzy) -- the letters in order
// ("vsc" in "Visual Studio Code"). Plain Win32, no DIL.
//
// (A small cousin of Filo's listing.cpp match_score, until
// Filo's is a shared module.)
#pragma once

#include <string>
#include <vector>

namespace wz {
namespace engine {

// Lower case, accents dropped ("Ação" -> "acao").
std::wstring fold(const std::wstring& s);

// A name folded once (kept with the app list), with where its words start --
// found on the name as written, so "VisualStudio" and "VSCode" have theirs
// (the folded text has no capitals left to tell).
struct FoldedName
{
    std::wstring      text;     // fold() of the name
    std::vector<bool> starts;   // per character of `text`: a word starts there
};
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
