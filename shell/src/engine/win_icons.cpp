// See win_icons.h.

#include "src/engine/win_icons.h"
#include "src/work.h"

#include "src/engine/path_util.h"   // IsQuickLocalPath

#include "dil/runtime/dil.h"
#include "dil/runtime/dil_after.h"
#include "dil/runtime/dil_log.h"

#include <shellapi.h>
#include <shlobj.h>
#include <propkey.h>
#include <propsys.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <atomic>
#include <condition_variable>
#include <functional>
#include <map>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace wz {
namespace engine {

namespace {

// One shell call for an icon at a time (IShellItemImageFactory, the Change
// Icon dialog's extraction): several workers asking the shell at once left
// some empty in Filo. Only the shell's: a window's own icon, drawn into a DIB
// of the caller's (icon_rgba), takes no lock -- it waited behind every
// apps-menu icon and every cold file's GetImage before, and a new task
// button's icon with it.
std::mutex g_one;

// wzfile ids: the path behind each, so a source never carries a path's '#' or '?'.
std::mutex                           g_files_lock;
std::vector<std::wstring>            g_files;
std::unordered_map<std::wstring, int> g_file_ids;

// AppUserModelIDs with no app in the Apps folder (some unpackaged apps set
// one of their own): asking for "shell:AppsFolder\<id>" makes the shell look
// through every app before it says none -- once each, not at every drawing.
// Emptied after an app scan (forget_missing_app_ids).
std::mutex                       g_missing_lock;
std::unordered_set<std::wstring> g_missing_ids;

std::wstring widen(const std::string& s)
{
    if (s.empty())
        return {};
    int          n = ::MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w((size_t)n, L'\0');
    ::MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
    return w;
}

// COM on the worker thread, once per thread (IShellItemImageFactory).
void com_once()
{
    thread_local bool done = false;
    if (!done)
    {
        ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        done = true;
    }
}

int icon_width(HICON h)
{
    ICONINFO ii{};
    if (!h || !::GetIconInfo(h, &ii))
        return 0;
    BITMAP  bm{};
    HBITMAP src = ii.hbmColor ? ii.hbmColor : ii.hbmMask;
    int     w   = (src && ::GetObjectW(src, sizeof bm, &bm)) ? bm.bmWidth : 0;
    if (ii.hbmColor)
        ::DeleteObject(ii.hbmColor);
    if (ii.hbmMask)
        ::DeleteObject(ii.hbmMask);
    return w;
}

// set_idlist_finder's.
std::atomic<bool (*)(const std::wstring&, std::vector<unsigned char>&)> g_find_idlist{ nullptr };

// A file's icon at `size`, through the shell, as the taskbar draws pins: from
// the 256 px asset when there is one. As a 32-bit HBITMAP (premultiplied BGRA).
// A shell name that does not parse back ("::..."): by the ID list the finder
// has for it (set_idlist_finder).
HBITMAP shell_bitmap(const std::wstring& path, int size)
{
    HBITMAP     bmp  = nullptr;
    IShellItem* item = nullptr;
    HRESULT     hr   = ::SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(&item));
    if (FAILED(hr) && path.compare(0, 2, L"::") == 0)
    {
        std::vector<unsigned char> idlist;
        auto                       find = g_find_idlist.load();
        if (find && find(path, idlist) && idlist.size() >= sizeof(USHORT))
            hr = ::SHCreateItemFromIDList(reinterpret_cast<PCIDLIST_ABSOLUTE>(idlist.data()), IID_PPV_ARGS(&item));
    }
    if (SUCCEEDED(hr) && item)
    {
        IShellItemImageFactory* f = nullptr;
        if (SUCCEEDED(item->QueryInterface(IID_PPV_ARGS(&f))))
        {
            SIZE sz{ size, size };
            if (FAILED(f->GetImage(sz, (SIIGBF)(SIIGBF_ICONONLY | SIIGBF_SCALEUP), &bmp)))
                bmp = nullptr;
            f->Release();
        }
        item->Release();
    }
    return bmp;
}

bool bitmap_rgba(HBITMAP bmp, std::vector<uint8_t>& rgba, int& width, int& height)
{
    BITMAP bm{};
    if (!::GetObjectW(bmp, sizeof bm, &bm) || bm.bmBitsPixel != 32 || bm.bmWidth <= 0)
        return false;
    const int  w = bm.bmWidth, h = std::abs(bm.bmHeight);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize        = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth       = w;
    bi.bmiHeader.biHeight      = -h;
    bi.bmiHeader.biPlanes      = 1;
    bi.bmiHeader.biBitCount    = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    std::vector<uint8_t> bgra((size_t)w * (size_t)h * 4);
    HDC dc = ::GetDC(nullptr);
    int got = ::GetDIBits(dc, bmp, 0, (UINT)h, bgra.data(), &bi, DIB_RGB_COLORS);
    ::ReleaseDC(nullptr, dc);
    if (got != h)
        return false;
    rgba.resize(bgra.size());
    for (size_t k = 0; k < (size_t)w * (size_t)h; ++k)
    {
        uint8_t b = bgra[k * 4], g = bgra[k * 4 + 1], r = bgra[k * 4 + 2], a = bgra[k * 4 + 3];
        if (a > 0 && a < 255)
        {
            r = (uint8_t)std::min(255, (r * 255 + a / 2) / a);
            g = (uint8_t)std::min(255, (g * 255 + a / 2) / a);
            b = (uint8_t)std::min(255, (b * 255 + a / 2) / a);
        }
        rgba[k * 4]     = r;
        rgba[k * 4 + 1] = g;
        rgba[k * 4 + 2] = b;
        rgba[k * 4 + 3] = a;
    }
    width  = w;
    height = h;
    return true;
}

// An HICON drawn at w x h as straight RGBA (Filo's icons.cpp: an icon with no
// alpha is drawn over black and white, and what follows the background is
// see-through).
bool icon_rgba(HICON icon, int w, int h, std::vector<uint8_t>& rgba, int& width, int& height)
{
    BITMAPINFO bi{};
    bi.bmiHeader.biSize        = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth       = w;
    bi.bmiHeader.biHeight      = -h;
    bi.bmiHeader.biPlanes      = 1;
    bi.bmiHeader.biBitCount    = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void*   bits = nullptr;
    HDC     dc   = ::CreateCompatibleDC(nullptr);
    HBITMAP bmp  = dc ? ::CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0) : nullptr;
    bool    ok   = false;
    if (dc && bmp && bits)
    {
        HGDIOBJ old = ::SelectObject(dc, bmp);
        memset(bits, 0, (size_t)w * (size_t)h * 4);
        ::DrawIconEx(dc, 0, 0, icon, w, h, 0, nullptr, DI_NORMAL);
        ::GdiFlush();
        rgba.resize((size_t)w * (size_t)h * 4);
        const uint8_t* src   = (const uint8_t*)bits;
        bool           alpha = false;
        for (size_t k = 0; k < (size_t)w * (size_t)h && !alpha; ++k)
            alpha = src[k * 4 + 3] != 0;
        std::vector<uint8_t> over_black;
        if (!alpha)
        {
            over_black.assign(src, src + (size_t)w * (size_t)h * 4);
            memset(bits, 0xFF, (size_t)w * (size_t)h * 4);
            ::DrawIconEx(dc, 0, 0, icon, w, h, 0, nullptr, DI_NORMAL);
            ::GdiFlush();
            src = over_black.data();
        }
        const uint8_t* white = (const uint8_t*)bits;
        for (size_t k = 0; k < (size_t)w * (size_t)h; ++k)
        {
            uint8_t b = src[k * 4], g = src[k * 4 + 1], r = src[k * 4 + 2], a = src[k * 4 + 3];
            if (!alpha)
                a = (b == white[k * 4] && g == white[k * 4 + 1] && r == white[k * 4 + 2]) ? 255 : 0;
            else if (a > 0 && a < 255)
            {
                r = (uint8_t)std::min(255, (r * 255 + a / 2) / a);
                g = (uint8_t)std::min(255, (g * 255 + a / 2) / a);
                b = (uint8_t)std::min(255, (b * 255 + a / 2) / a);
            }
            rgba[k * 4]     = r;
            rgba[k * 4 + 1] = g;
            rgba[k * 4 + 2] = b;
            rgba[k * 4 + 3] = a;
        }
        width  = w;
        height = h;
        ok     = true;
        ::SelectObject(dc, old);
    }
    if (bmp)
        ::DeleteObject(bmp);
    if (dc)
        ::DeleteDC(dc);
    return ok;
}

// The window's process's program (path_util.h).
std::wstring process_path(HWND hwnd) { return GetWindowProcessPath(hwnd); }

bool is_packaged_host(const std::wstring& path)
{
    size_t slash = path.find_last_of(L"\\/");
    return _wcsicmp(path.c_str() + (slash == std::wstring::npos ? 0 : slash + 1), L"ApplicationFrameHost.exe") == 0;
}

// The window's AppUserModelID (its property store), "" when it has none.
std::wstring window_aumid(HWND hwnd)
{
    std::wstring    id;
    IPropertyStore* ps = nullptr;
    if (SUCCEEDED(::SHGetPropertyStoreForWindow(hwnd, IID_PPV_ARGS(&ps))) && ps)
    {
        PROPVARIANT pv;
        PropVariantInit(&pv);
        if (SUCCEEDED(ps->GetValue(PKEY_AppUserModel_ID, &pv)) && pv.vt == VT_LPWSTR && pv.pwszVal)
            id = pv.pwszVal;
        PropVariantClear(&pv);
        ps->Release();
    }
    return id;
}

// Whether the icon `own` is the picture `theirs` (the program's, `tw` x `th`
// RGBA): `own` drawn at that size and compared, pixel by pixel (the mean
// difference of their channels small). Not the same: the window has an icon
// of its own. Not known (not drawn alike): taken as the same, as before this
// check. The program's picture is the one fetched for the button's size, so
// the same shell call serves the check and the drawing (it was fetched twice,
// at the icon's own size and at the button's).
bool same_picture(HICON own, const std::vector<uint8_t>& theirs, int tw, int th)
{
    std::vector<uint8_t> mine;
    int                  mw = 0, mh = 0;
    if (tw <= 0 || th <= 0 || !icon_rgba(own, tw, th, mine, mw, mh))
        return true;
    if (tw != mw || th != mh || theirs.size() != mine.size() || mine.empty())
        return true;
    // Each channel's difference, colour weighted by how opaque the pixel is
    // in either (a see-through pixel's colour means nothing).
    double diff = 0;
    for (size_t k = 0; k + 3 < mine.size(); k += 4)
    {
        const int a  = std::max(mine[k + 3], theirs[k + 3]);
        double    dc = 0;
        for (int c = 0; c < 3; ++c)
            dc += std::abs((int)mine[k + c] - (int)theirs[k + c]);
        diff += dc * a / 255.0 + std::abs((int)mine[k + 3] - (int)theirs[k + 3]);
    }
    constexpr double kSameMean = 24.0;   // per channel, of 255: scaling and rounding, not another picture
    return diff / (double)mine.size() <= kSameMean;
}

// A window whose button got Windows' generic picture, said once each in
// shell.log with what it answered (window_rgba): how a hung app's ghost
// window (class "Ghost", dwm.exe's, no icon) was found to have a button of
// its own (WindowTracker::acting).
std::mutex                g_generic_lock;
std::unordered_set<HWND>  g_generic_logged;

void log_generic(HWND hwnd, const char* how, int asked, int answered, bool hung, const std::wstring& exe)
{
    {
        std::lock_guard<std::mutex> lock(g_generic_lock);
        if (g_generic_logged.size() > 256)
            g_generic_logged.clear();
        if (!g_generic_logged.insert(hwnd).second)
            return;
    }
    wchar_t cls[64] = {};
    ::GetClassNameW(hwnd, cls, 64);
    dil::log_info("winzee", "icons: %p (%ls) %s; WM_GETICON answered %d of %d%s, minimized %d, exe '%ls'",
                  (void*)hwnd, cls, how, answered, asked, hung ? " (hung)" : "", ::IsIconic(hwnd) ? 1 : 0,
                  exe.c_str());
}

// winzoo's IconCache::LoadForWindow, drawing straight to RGBA.
bool window_rgba(HWND hwnd, int size, std::vector<uint8_t>& rgba, int& width, int& height)
{
    if (!::IsWindow(hwnd))
        return false;

    // 1. The window's own icon, the largest it has. Windows' generic icon is
    //    none of its own: a class registered with it (Qt's, Calibre's
    //    "Qt6101QWindowIcon": LoadIcon(IDI_APPLICATION), one handle shared by
    //    every process), or a window that set it. Taken as its own, at 40 px
    //    it passed this step whenever the window was slow to answer
    //    WM_GETICON -- Calibre, busy loading its library as it opened -- and
    //    the button kept the generic icon (tools\window-icon-dump.ps1). The program's
    //    artwork (step 3) instead.
    static const HICON generic = ::LoadIconW(nullptr, MAKEINTRESOURCEW(32512) /* IDI_APPLICATION */);
    HICON own      = nullptr;
    int   own_size = 0;
    auto  consider = [&](HICON src) {
        if (!src || src == generic)
            return;
        HICON copy = ::CopyIcon(src);
        if (!copy)
            return;
        int w = icon_width(copy);
        if (w > own_size)
        {
            if (own)
                ::DestroyIcon(own);
            own      = copy;
            own_size = w;
        }
        else
            ::DestroyIcon(copy);
    };
    // A window Windows already knows is not answering is not asked: each of
    // the three asks waited its 50 ms out, here and again in read_icon_sig.
    // Its class's icons, and its program's, still serve.
    const bool answers  = !::IsHungAppWindow(hwnd);
    int        asked    = 0;   // for the log (log_generic)
    int        answered = 0;
    auto       ask      = [&](WPARAM which) -> HICON {
        if (!answers)
            return nullptr;
        DWORD_PTR r = 0;
        ++asked;
        if (!::SendMessageTimeoutW(hwnd, WM_GETICON, which, 0, SMTO_ABORTIFHUNG, 50, &r))
            return nullptr;
        ++answered;
        return (HICON)r;
    };
    consider(ask(ICON_BIG));
    // The class's small icon, when its big one is the generic: Windows' own
    // copy of it, another handle -- left out with it.
    const HICON class_icon    = (HICON)::GetClassLongPtrW(hwnd, GCLP_HICON);
    const bool  class_generic = class_icon && class_icon == generic;
    consider(class_icon);
    consider(ask(ICON_SMALL2));
    consider(ask(ICON_SMALL));
    if (!class_generic)
        consider((HICON)::GetClassLongPtrW(hwnd, GCLP_HICONSM));

    bool ok = false;
    if (own && own_size >= size)
        ok = icon_rgba(own, size, size, rgba, width, height);

    // 2. Small or none: the app's icon by its AppUserModelID, as Windows'
    //    taskbar shows it (shell:AppsFolder\<aumid>). A packaged app's frame
    //    (Calculator's ApplicationFrameWindow) gives no icon at all and its
    //    process is ApplicationFrameHost's: it had Windows' generic one
    //    (tools\window-icon-probe.ps1). An ID with no app in the
    //    Apps folder (some unpackaged apps set one) finds nothing: step 3.
    if (!ok)
    {
        const std::wstring aumid = window_aumid(hwnd);
        bool               known_missing = false;
        if (!aumid.empty())
        {
            std::lock_guard<std::mutex> lock(g_missing_lock);
            known_missing = g_missing_ids.count(aumid) != 0;
        }
        if (!aumid.empty() && !known_missing)
        {
            HBITMAP bmp = nullptr;
            {
                std::lock_guard<std::mutex> lock(g_one);
                bmp = shell_bitmap(L"shell:AppsFolder\\" + aumid, size);
            }
            if (bmp)
            {
                ok = bitmap_rgba(bmp, rgba, width, height);
                ::DeleteObject(bmp);
            }
            else
            {
                std::lock_guard<std::mutex> lock(g_missing_lock);
                g_missing_ids.insert(aumid);
            }
        }
    }
    // 3. The exe's own artwork at full size (not for the packaged-app host,
    //    whose exe icon is a generic one) -- when the window has no icon of
    //    its own, or the one it has is that same picture, smaller. A window
    //    whose own icon is another picture (a document's, a profile's) keeps
    //    it, scaled up (step 4): from about 135 % scaling the 32 px icon most
    //    windows give is smaller than the button asks, and every such window
    //    showed its program's icon instead of its own.
    std::wstring exe;
    if (!ok)
    {
        exe = process_path(hwnd);
        if (!exe.empty() && !is_packaged_host(exe))
        {
            HBITMAP bmp = nullptr;
            {
                std::lock_guard<std::mutex> lock(g_one);
                bmp = shell_bitmap(exe, size);
            }
            std::vector<uint8_t> theirs;
            int                  tw = 0, th = 0;
            const bool           drawn = bmp && bitmap_rgba(bmp, theirs, tw, th);
            if (bmp)
                ::DeleteObject(bmp);
            if (drawn && (!own || same_picture(own, theirs, tw, th)))
            {
                rgba   = std::move(theirs);
                width  = tw;
                height = th;
                ok     = true;
            }
        }
    }
    // 4. The window's small icon, scaled up.
    if (!ok && own)
        ok = icon_rgba(own, size, size, rgba, width, height);
    // 5. Windows' default.
    if (!ok)
    {
        HICON def = (HICON)::LoadImageW(nullptr, MAKEINTRESOURCEW(32512) /* IDI_APPLICATION */, IMAGE_ICON, size,
                                        size, LR_SHARED);
        ok        = def && icon_rgba(def, size, size, rgba, width, height);
        log_generic(hwnd, "has no icon, nor its program: the generic icon", asked, answered, !answers, exe);
    }
    if (own)
        ::DestroyIcon(own);
    return ok;
}

int size_of(int want_w, int want_h)
{
    int s = std::max(want_w, want_h);
    if (s <= 0)
        s = 32;
    return std::clamp(s, 16, 256);
}

// Each button's picture (win_icons.h ghost_icon_source): the one last drawn
// for its window, by the size it was drawn at -- replaced each time the
// window's icon is drawn again (a new icon, a badge the app drew into it).
// And the copies the closing buttons' shrinking ghosts show, by ghost: taken
// from their window's as the button leaves, never read from the window
// again. (Asked of the window as it went, the copy was a window tearing down:
// WM_GETICON unanswered, its AppUserModelID gone, the exe's icon instead --
// File Explorer's turned into explorer.exe's; or, gone, one
// clear pixel.)
struct Drawn
{
    std::vector<uint8_t> rgba;
    int                  width  = 0;
    int                  height = 0;
};
using Sizes = std::map<int, Drawn>;   // by the size it was drawn at
std::atomic<bool>               g_keep_pics{ false };   // keep_button_pictures
std::mutex                      g_pics_lock;
std::unordered_map<HWND, Sizes> g_window_pics;
std::unordered_map<int, Sizes>  g_ghost_pics;

// The picture of `sizes` drawn at `size`, else the nearest one bigger, else
// the biggest.
const Drawn* pick(const Sizes& sizes, int size)
{
    if (sizes.empty())
        return nullptr;
    auto it = sizes.lower_bound(size);
    return it != sizes.end() ? &it->second : &sizes.rbegin()->second;
}

// "image://wzwin/<hwnd>/<gen>"
bool provide_window(const char* id, int want_w, int want_h, std::vector<uint8_t>& rgba, int& width, int& height)
{
    char*              end = nullptr;
    unsigned long long h   = strtoull(id, &end, 10);
    if (end == id)
        return false;
    // A window gone before its button's icon was drawn (one that came and
    // went as the monitors woke): nothing to draw, and no failure -- each was
    // an ERROR line of DIL's in shell.log, 47 in four days. One clear pixel;
    // its button is going too.
    if (!::IsWindow((HWND)(uintptr_t)h))
    {
        rgba.assign(4, 0);
        width = height = 1;
        return true;
    }
    const int size = size_of(want_w, want_h);
    com_once();   // the window's property store, the shell's pictures
    const bool ok = window_rgba((HWND)(uintptr_t)h, size, rgba, width, height);   // locks for the shell's part
    if (ok && g_keep_pics.load())
    {
        std::lock_guard<std::mutex> lock(g_pics_lock);
        g_window_pics[(HWND)(uintptr_t)h][size] = Drawn{ rgba, width, height };
    }
    return ok;
}

// "image://wzghost/<ghost>": a closing button's copy of its picture.
bool provide_ghost(const char* id, int want_w, int want_h, std::vector<uint8_t>& rgba, int& width, int& height)
{
    const int                   ghost = atoi(id);
    std::lock_guard<std::mutex> lock(g_pics_lock);
    auto                        it = g_ghost_pics.find(ghost);
    const Drawn*                d  = it != g_ghost_pics.end() ? pick(it->second, size_of(want_w, want_h)) : nullptr;
    if (!d)
    {
        rgba.assign(4, 0);   // let go already: nothing to draw, and no failure
        width = height = 1;
        return true;
    }
    rgba   = d->rgba;
    width  = d->width;
    height = d->height;
    return true;
}

// A file on a share, or on a mapped or removable drive (not a shell name,
// not this machine's own disk): reaching it may wait a network timeout.
bool remote_file(const std::wstring& p)
{
    const bool drive = p.size() > 2 && p[1] == L':' && (p[2] == L'\\' || p[2] == L'/');
    const bool unc   = p.size() > 2 && p[0] == L'\\' && p[1] == L'\\' && p[2] != L'?';
    return (drive || unc) && !IsQuickLocalPath(p);
}

// Such files found out of reach, and until when (GetTickCount64) that is
// taken for granted: not asked again -- another timeout -- at every drawing.
constexpr ULONGLONG                          kUnreachableMs = 60000;
std::mutex                                   g_unreachable_lock;
std::unordered_map<std::wstring, ULONGLONG>  g_unreachable;

// Whether the remote file `path` cannot be reached now. Asked of the disk
// here, by the caller's own worker and under no lock: a share that is slow or
// gone answers after a network timeout, and asked under g_one (inside the
// shell's GetImage) every other icon -- windows', pins', the apps menu's --
// waited that long behind one pin.
bool out_of_reach(const std::wstring& path)
{
    const ULONGLONG now = ::GetTickCount64();
    {
        std::lock_guard<std::mutex> lock(g_unreachable_lock);
        if (auto it = g_unreachable.find(path); it != g_unreachable.end())
        {
            if (now < it->second)
                return true;
            g_unreachable.erase(it);
        }
    }
    if (::GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES)
        return false;
    std::lock_guard<std::mutex> lock(g_unreachable_lock);
    g_unreachable[path] = ::GetTickCount64() + kUnreachableMs;
    return true;
}

// "image://wzfile/<n>"
bool provide_file(const char* id, int want_w, int want_h, std::vector<uint8_t>& rgba, int& width, int& height)
{
    std::wstring path;
    {
        std::lock_guard<std::mutex> lock(g_files_lock);
        int n = atoi(id);
        if (n < 0 || (size_t)n >= g_files.size())
            return false;
        path = g_files[(size_t)n];
    }
    // A remote file out of reach: Windows' generic icon below, the shell
    // not asked for its own (out_of_reach says why, and waits outside g_one).
    const bool unreachable = path.find(L'|') == std::wstring::npos && remote_file(path) && out_of_reach(path);
    std::lock_guard<std::mutex> lock(g_one);
    com_once();
    bool      ok   = false;
    const int size = size_of(want_w, want_h);
    // "<icon file>|<index>": an icon picked in Windows' Change Icon dialog (a
    // pinned group's own, src/pins.cpp ask_group_icon), the file perhaps
    // with %SystemRoot% in it, the index negative for a resource id.
    if (const size_t bar = path.rfind(L'|'); bar != std::wstring::npos)
    {
        wchar_t file[MAX_PATH] = {};
        // Expanded only when it fits: over MAX_PATH the call says how much
        // room it needs and leaves `file` as it was.
        if (const DWORD n = ::ExpandEnvironmentStringsW(path.substr(0, bar).c_str(), file, MAX_PATH); n && n <= MAX_PATH)
        {
            HICON icon = nullptr;
            if (::SHDefExtractIconW(file, _wtoi(path.c_str() + bar + 1), 0, &icon, nullptr, (UINT)size) == S_OK && icon)
            {
                ok = icon_rgba(icon, size, size, rgba, width, height);
                ::DestroyIcon(icon);
            }
        }
    }
    else if (HBITMAP bmp = unreachable ? nullptr : shell_bitmap(path, size))
    {
        ok = bitmap_rgba(bmp, rgba, width, height);
        ::DeleteObject(bmp);
    }
    // A file that is gone (a pin whose app was removed or renamed and not
    // healed yet): Windows' generic program icon, not an empty spot (the
    // log's "provider had nothing" for such pins).
    if (!ok)
    {
        SHSTOCKICONINFO sii{ sizeof sii };
        if (SUCCEEDED(::SHGetStockIconInfo(SIID_APPLICATION, SHGSI_ICON | SHGSI_LARGEICON, &sii)) && sii.hIcon)
        {
            ok = icon_rgba(sii.hIcon, size, size, rgba, width, height);
            ::DestroyIcon(sii.hIcon);
        }
    }
    return ok;
}

} // namespace

bool icon_to_rgba(HICON icon, int max_side, std::vector<uint8_t>& rgba, int& width, int& height)
{
    if (!icon)
        return false;
    int side = icon_width(icon);
    if (side <= 0)
        side = 16;
    side = std::min(side, max_side);
    // Not under g_one: this runs on the frame thread, inside the link's
    // WM_COPYDATA, and g_one is held by the icon workers across shell calls
    // that can take hundreds of ms (a cold file's GetImage) -- the bar froze
    // meanwhile and winzee.dll's send timed out, losing the record. Drawing
    // an HICON into a DIB of its own needs no shell and shares no GDI object.
    return icon_rgba(icon, side, side, rgba, width, height);
}

// ---- Whether a window's icon changed (check_window_icon)

namespace {

// A window's icon handles, in window_rgba's order: another picture has
// another handle. And its AppUserModelID's hash (h[5]): a packaged app's
// frame has no icon handle at all, and gets its picture by the ID -- which
// comes after the frame does, with its content.
struct IconSig
{
    uintptr_t h[6] = {};
    bool operator==(const IconSig& o) const { return memcmp(h, o.h, sizeof h) == 0; }
};

// What the window answers now. Not answered -- WM_GETICON timed out (a busy
// window, or one closing: Explorer's, as it goes, answers nothing while it
// still sends its title and redraw events), its AppUserModelID no longer to
// be read -- is not another icon: what was read before (`was`) stands. It was
// read as none, so the window's icon "changed", its button drew it again from
// the closing window and showed the exe's icon instead of its own, and its
// shrinking copy kept that.
IconSig read_icon_sig(HWND hwnd, const IconSig* was)
{
    IconSig s;
    // Not answering, as Windows has it: not asked (what was read before stands).
    const bool answers = !::IsHungAppWindow(hwnd);
    auto       ask     = [&](int at, WPARAM which) {
        DWORD_PTR r = 0;
        if (answers && ::SendMessageTimeoutW(hwnd, WM_GETICON, which, 0, SMTO_ABORTIFHUNG, 50, &r))
            s.h[at] = (uintptr_t)r;
        else if (was)
            s.h[at] = was->h[at];
    };
    ask(0, ICON_BIG);
    s.h[1] = (uintptr_t)::GetClassLongPtrW(hwnd, GCLP_HICON);
    ask(2, ICON_SMALL2);
    ask(3, ICON_SMALL);
    s.h[4] = (uintptr_t)::GetClassLongPtrW(hwnd, GCLP_HICONSM);
    const std::wstring aumid = window_aumid(hwnd);
    s.h[5] = aumid.empty() ? (was ? was->h[5] : 0) : (uintptr_t)std::hash<std::wstring>{}(aumid);
    return s;
}

std::mutex                                           g_check_lock;
std::condition_variable                              g_check_wake;
// One entry a window: who to tell, and when it is due (GetTickCount64).
struct Check
{
    HWND                  hwnd = nullptr;
    std::function<void()> changed;
    ULONGLONG             due = 0;
};
std::vector<Check>                                   g_check_queue;
std::unordered_map<HWND, IconSig>                    g_icon_sigs;
// When each window was last asked. A window is asked at most once in
// kCheckGapMs, the last ask always made: Windows says "redraw" for every
// title change, and each ask is three messages to the window and a read of
// its property store -- a terminal or a player with a busy title was asked
// as often as its title moved.
std::unordered_map<HWND, ULONGLONG>                  g_checked_at;
constexpr ULONGLONG                                  kCheckGapMs = 300;
bool                                                 g_check_started = false;

void check_worker()
{
    com_once();   // the window's property store (window_aumid)
    for (;;)
    {
        HWND                  hwnd = nullptr;
        std::function<void()> changed;
        {
            std::unique_lock<std::mutex> lock(g_check_lock);
            for (;;)
            {
                g_check_wake.wait(lock, [] { return !g_check_queue.empty(); });
                // The one due first; not due yet: waited for (a new entry,
                // or one taken away, wakes this to look again).
                auto first = std::min_element(g_check_queue.begin(), g_check_queue.end(),
                                              [](const Check& a, const Check& b) { return a.due < b.due; });
                const ULONGLONG now = ::GetTickCount64();
                if (first->due > now)
                {
                    g_check_wake.wait_for(lock, std::chrono::milliseconds(first->due - now));
                    continue;
                }
                hwnd    = first->hwnd;
                changed = std::move(first->changed);
                g_check_queue.erase(first);
                g_checked_at[hwnd] = now;
                break;
            }
        }
        if (!::IsWindow(hwnd))
            continue;
        IconSig was;
        bool    known = false;
        {
            std::lock_guard<std::mutex> lock(g_check_lock);
            if (auto it = g_icon_sigs.find(hwnd); it != g_icon_sigs.end())
            {
                was   = it->second;
                known = true;
            }
        }
        const IconSig now = read_icon_sig(hwnd, known ? &was : nullptr);
        // Gone while it was read (forget_window_icon ran meanwhile, or is
        // about to): nothing kept of it -- its signature stayed for good, and
        // a later window given the handle started from it.
        if (!::IsWindow(hwnd))
            continue;
        bool differs;
        {
            std::lock_guard<std::mutex> lock(g_check_lock);
            // Forgotten while it was read (forget_window_icon drops its
            // g_checked_at, set as it was taken above): a window still there
            // but no longer tracked -- hidden, retitled to nothing. Kept, its
            // signature outlived its button, and its changed() redrew a row
            // that was gone.
            if (!g_checked_at.count(hwnd))
                continue;
            auto it = g_icon_sigs.find(hwnd);
            differs = it == g_icon_sigs.end() || !(it->second == now);
            g_icon_sigs[hwnd] = now;
        }
        if (differs && changed)
            dil::post(std::move(changed));
    }
}

} // namespace

void check_window_icon(HWND hwnd, std::function<void()> changed)
{
    std::lock_guard<std::mutex> lock(g_check_lock);
    for (const auto& q : g_check_queue)
        if (q.hwnd == hwnd)
            return;   // waiting already: read once, with what it has then
    // Asked a moment ago: again once kCheckGapMs have passed since.
    ULONGLONG due = ::GetTickCount64();
    if (auto it = g_checked_at.find(hwnd); it != g_checked_at.end() && it->second + kCheckGapMs > due)
        due = it->second + kCheckGapMs;
    g_check_queue.push_back(Check{ hwnd, std::move(changed), due });
    if (!g_check_started)
    {
        g_check_started = true;
        work::run("icons: window icon checks", &check_worker, work::Lasting);
    }
    g_check_wake.notify_one();
}

void forget_window_icon(HWND hwnd)
{
    std::lock_guard<std::mutex> lock(g_check_lock);
    g_icon_sigs.erase(hwnd);
    g_checked_at.erase(hwnd);
    g_check_queue.erase(std::remove_if(g_check_queue.begin(), g_check_queue.end(),
                                       [hwnd](const Check& q) { return q.hwnd == hwnd; }),
                        g_check_queue.end());
}

void start_window_icons()
{
    dil::add_image_sized_provider("wzwin", &provide_window);
    dil::add_image_sized_provider("wzghost", &provide_ghost);
    dil::add_image_sized_provider("wzfile", &provide_file);
}

void keep_button_pictures(bool on)
{
    g_keep_pics = on;
    if (on)
        return;
    std::lock_guard<std::mutex> lock(g_pics_lock);
    g_window_pics.clear();
    g_ghost_pics.clear();
}

std::string ghost_icon_source(HWND hwnd, int ghost)
{
    std::lock_guard<std::mutex> lock(g_pics_lock);
    auto                        it = g_window_pics.find(hwnd);
    if (it == g_window_pics.end() || it->second.empty())
        return std::string();
    g_ghost_pics[ghost] = it->second;
    return "image://wzghost/" + std::to_string(ghost);
}

void drop_ghost_icons(const std::vector<int>& ghosts)
{
    std::lock_guard<std::mutex> lock(g_pics_lock);
    for (int g : ghosts)
        g_ghost_pics.erase(g);
}

void keep_window_pictures(const std::vector<HWND>& live)
{
    std::unordered_set<HWND>    keep(live.begin(), live.end());
    std::lock_guard<std::mutex> lock(g_pics_lock);
    for (auto it = g_window_pics.begin(); it != g_window_pics.end();)
        it = keep.count(it->first) ? std::next(it) : g_window_pics.erase(it);
}

// Rebuilt icons: bumped by bump_icon_generation(), at the end of every source
// (the providers read only the number in front).
std::atomic<uint32_t> g_icon_gen{ 0 };

std::string window_icon_source(HWND hwnd, uint32_t gen)
{
    return "image://wzwin/" + std::to_string((unsigned long long)(uintptr_t)hwnd) + "/" + std::to_string(gen) + "/" +
           std::to_string(g_icon_gen.load());
}

void bump_icon_generation() { ++g_icon_gen; }

void set_idlist_finder(bool (*find)(const std::wstring& parsing, std::vector<unsigned char>& out))
{
    g_find_idlist = find;
}

void forget_missing_app_ids()
{
    std::lock_guard<std::mutex> lock(g_missing_lock);
    g_missing_ids.clear();
}

std::string file_icon_source(const std::string& path_utf8)
{
    std::wstring                path = widen(path_utf8);
    std::lock_guard<std::mutex> lock(g_files_lock);
    auto                        it = g_file_ids.find(path);
    int                         n  = 0;
    if (it != g_file_ids.end())
        n = it->second;
    else
    {
        n = (int)g_files.size();
        g_files.push_back(path);
        g_file_ids.emplace(path, n);
    }
    return "image://wzfile/" + std::to_string(n) + "/" + std::to_string(g_icon_gen.load());
}

} // namespace engine
} // namespace wz
