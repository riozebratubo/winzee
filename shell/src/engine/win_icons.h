// Window icons for the task buttons, as an image provider: an Image whose
// source is window_icon_source(hwnd, gen) is drawn from that window's icon,
// on DIL's picture worker (asynchronous: true), at the size it asks for.
// Which icon is winzoo's choice (IconCache::LoadForWindow): the window's own
// when it is big enough, else the exe's at full resolution, else the window's
// small one; packaged apps keep the window's. The HICON -> RGBA step is
// Filo's (icons.cpp), mask-only icons included.
#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace wz {
namespace engine {

// Registers the providers ("wzwin", "wzghost", "wzfile"). Once, before the bars show.
void start_window_icons();

// An HICON as straight RGBA at its own size (at most `max_side`); false when
// it cannot be drawn. Any thread.
bool icon_to_rgba(HICON icon, int max_side, std::vector<uint8_t>& rgba, int& width, int& height);

// "image://wzwin/<hwnd>/<gen>": a new `gen` draws the icon again.
std::string window_icon_source(HWND hwnd, uint32_t gen);

// Each button's picture: the one last drawn for its window (at each size a
// bar asked for), kept as it is read again -- the app setting another icon,
// a badge drawn into it -- so it is always what the button shows now.
// A closing button's shrinking copy (the bar's TaskGhost) shows a copy of
// it, taken as the button leaves -- not the window asked again, which may be
// closing or gone by then: ghost_icon_source(hwnd, ghost) takes that copy
// and names it ("image://wzghost/<ghost>"; "" when the button's picture was
// never drawn). drop_ghost_icons() lets the copies go (the shrinking done, a
// new batch of ghosts); keep_window_pictures() the buttons' pictures of
// windows no longer tracked. Frame thread (the provider writes them from
// DIL's picture worker, under a lock).
// Kept only while `on` (animateButtonOpenClose: nothing else shows them);
// off, the pictures kept go too. Frame thread.
void        keep_button_pictures(bool on);
std::string ghost_icon_source(HWND hwnd, int ghost);
void        drop_ghost_icons(const std::vector<int>& ghosts);
void        keep_window_pictures(const std::vector<HWND>& live);

// Whether `hwnd`'s icon is another one than when it was last asked: its icon
// handles (WM_GETICON's and its class's) are read on a worker thread of this
// module's -- the app answers them, and may be slow -- and `changed` is
// called on the frame thread when they differ (and the first time a window is
// asked about). Asked again while a check of the same window waits, it is
// checked once. Frame thread.
void check_window_icon(HWND hwnd, std::function<void()> changed);
// The window is gone: what was kept of its icon handles with it. Frame thread.
void forget_window_icon(HWND hwnd);

// An exe's or a shortcut's own icon, for pinned apps that are not running:
// "image://wzfile/<path>" (UTF-8, the path as it is).
std::string file_icon_source(const std::string& path_utf8);

// How file_icon_source reaches a shell name that does not parse back: the
// items of Windows' "All Tasks" folder ("::{26EE0668-...}\0\::{ED7BA470-...}\
// {C5361E07-...}", Device Manager's), which SHCreateItemFromParsingName and
// SHParseDisplayName both refuse (E_INVALIDARG) -- the apps menu's tool rows
// drew the generic icon. `find` gives the name's absolute ID
// list, false when it has none; called on the picture workers, any thread.
// Set once, by apps.cpp, before such a source is asked for.
void set_idlist_finder(bool (*find)(const std::wstring& parsing, std::vector<unsigned char>& out));

// "Rebuild icon cache": every source above changes once, so DIL loads each
// picture afresh (its cache is keyed by the source). The rows holding them
// are made again by their modules.
void bump_icon_generation();

// The apps were scanned again (apps.cpp): AppUserModelIDs that named no app
// of the Apps folder are looked up again (one may be installed now). Until
// then each is asked once, not at every drawing of its windows' icons.
// Any thread.
void forget_missing_app_ids();

} // namespace engine
} // namespace wz
