// A window's live thumbnail over its task button while the mouse rests on it
// (beyond Winzoo): DWM draws the window into a small popup of ours
// (DwmRegisterThumbnail), its title above. A click on it switches to the
// window, its close button closes it; it never activates itself. It goes
// when the mouse leaves both the button and it.
#include "src/thumbs.h"

#include "src/app.h"          // zoom
#include "src/bar_window.h"   // is_bar_window (column_anchor)
#include "src/settings.h"
#include "src/store.h"
#include "src/tasks.h"
#include "src/engine/window_tracker.h"

#include "dil/runtime/dil_after.h"
#include "dil/runtime/dil_log.h"

#include <windows.h>
#include <dwmapi.h>
#include <shellscalingapi.h>   // GetDpiForMonitor

#include <algorithm>
#include <cmath>   // lround (sized_dpi)
#include <map>
#include <string>
#include <vector>

#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "shcore.lib")

namespace wz {
namespace thumbs {

namespace {

constexpr wchar_t kClass[] = L"winzee.thumb";
// The rest before one shows (400 ms, about Windows'), and how long one stays
// up after the mouse left its button, so a move to the next button keeps it
// (120 ms): the settings thumbnailShowDelay and thumbnailHideDelay.
int show_ms() { return ui::Cfg::thumbnailShowDelay().value; }
int hide_ms() { return ui::Cfg::thumbnailHideDelay().value; }

HWND        g_wnd = nullptr;
HTHUMBNAIL  g_thumb = nullptr;
std::string g_key;          // the button hovered (or shown), "" none
std::string g_screen;
int         g_gen = 0;      // bumped on each hover change: stale timers do nothing
std::wstring g_title;
std::string g_shown;        // the window shown (its key)
std::string g_shownScreen;  // ...on this bar: g_screen is the button hovered's, maybe the next one already
bool        g_shownInColumn = false;   // ...for a stack column's entry, not a button on the bar
bool        g_tracking = false;   // TrackMouseEvent asked for this visit
bool        g_closeHot = false;   // the mouse is on the close button
// The part of the preview the left button went down on (part_at), kNoPart
// none: a click is a press and a release on the same one.
constexpr int kNoPart    = -3;
constexpr int kClosePart = -2;
constexpr int kBodyPart  = -1;   // 0 and up: the toolbar's buttons
int         g_pressed  = kNoPart;
HWND        g_peeking  = nullptr; // the window Windows is peeking at for us

// Each window's thumbnail toolbar (on_buttons), frame thread: the icons are
// the shell's own copies.
struct Button
{
    uint32_t     id    = 0;
    uint32_t     flags = 0;   // THBF_*
    HICON        icon  = nullptr;
    std::wstring tip;
};
std::map<HWND, std::vector<Button>> g_buttons;
int g_buttonHot = -1;   // the shown toolbar's button under the mouse, -1 none

constexpr uint32_t kThbfDisabled       = 0x01;
constexpr uint32_t kThbfDismissOnClick = 0x02;
constexpr uint32_t kThbfNoBackground   = 0x04;
constexpr uint32_t kThbfHidden         = 0x08;
constexpr uint32_t kThbfNonInteractive = 0x10;
constexpr WORD     kThbnClicked        = 0x1800;

void free_buttons(std::vector<Button>& b)
{
    for (auto& x : b)
        if (x.icon)
            ::DestroyIcon(x.icon);
    b.clear();
}

// The shown window's buttons that are drawn (not THBF_HIDDEN), in order.
std::vector<const Button*> shown_buttons()
{
    std::vector<const Button*> out;
    auto it = g_buttons.find(tasks::window_of(g_shown));
    if (it != g_buttons.end())
        for (const auto& b : it->second)
            if (!(b.flags & kThbfHidden))
                out.push_back(&b);
    return out;
}

// A monitor's DPI with Winzee's own size in it (app::zoom): the preview is
// drawn here, not by DIL, and grows with the rest.
UINT sized_dpi(UINT dpi) { return (UINT)std::lround(dpi * app::zoom()); }

// The toolbar's row under the picture: its height (dp), 0 with no buttons;
// and each button's square, centred in a row at the window's bottom.
constexpr int kStripDp  = 36;
constexpr int kButtonDp = 32;
constexpr int kButtonGapDp = 4;
std::vector<RECT> button_rects(HWND hwnd, size_t n)
{
    std::vector<RECT> out;
    if (!n)
        return out;
    RECT rc;
    ::GetClientRect(hwnd, &rc);
    const UINT dpi  = sized_dpi(::GetDpiForWindow(hwnd));
    const int  s    = MulDiv(kButtonDp, dpi, 96);
    const int  gap  = MulDiv(kButtonGapDp, dpi, 96);
    const int  strip = MulDiv(kStripDp, dpi, 96);
    const int  total = (int)n * s + (int)(n - 1) * gap;
    int        x     = (rc.right - total) / 2;
    const int  y     = rc.bottom - strip + (strip - s) / 2 - MulDiv(2, dpi, 96);
    for (size_t i = 0; i < n; ++i, x += s + gap)
        out.push_back(RECT{ x, y, x + s, y + s });
    return out;
}

int button_at(HWND hwnd, POINT pt)
{
    const auto shown = shown_buttons();
    const auto rects = button_rects(hwnd, shown.size());
    for (size_t i = 0; i < rects.size(); ++i)
        if (::PtInRect(&rects[i], pt))
            return (int)i;
    return -1;
}

// Aero Peek, as Windows' own taskbar previews ask for it: the window alone
// on the desktop, the others as glass outlines, until it is switched off.
// dwmapi's export by number only (113, "DwmpActivateLivePreview"):
// undocumented; five arguments since Windows 8.1 (ManagedShell's
// WindowHelper.PeekWindow calls it the same way). Setting peekOnPreview.
void peek(HWND target)
{
    if (target == g_peeking)
        return;
    using Fn = HRESULT(WINAPI*)(BOOL on, HWND target, HWND caller, UINT type, void* unknown);
    // Windows' own copy, by its System32 path (not whichever dwmapi.dll the
    // search order finds first).
    static const Fn fn = reinterpret_cast<Fn>(::GetProcAddress(
        ::LoadLibraryExW(L"dwmapi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32), MAKEINTRESOURCEA(113)));
    if (!fn)
        return;
    constexpr UINT kPeekWindow = 3;
    if (!target)
    {
        fn(FALSE, nullptr, g_wnd, kPeekWindow, nullptr);
        g_peeking = nullptr;
        return;
    }
    const HRESULT hr = fn(TRUE, target, g_wnd, kPeekWindow, nullptr);
    if (SUCCEEDED(hr))
    {
        g_peeking = target;
        return;
    }
    // Windows refuses while its own "Enable Peek" is off (Performance
    // Options; HKCU\Software\Microsoft\Windows\DWM\EnableAeroPeek = 0):
    // 0x80070032, "not supported". Said once.
    static bool told = false;
    if (!told)
    {
        told = true;
        dil::log_info("winzee", "peek: Windows refused (0x%08lX)%s", (unsigned long)hr,
                      hr == HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED) ? ": \"Enable Peek\" is off in Windows' Performance Options" : "");
    }
}

void hide_now();

// The title's size, in tenths of a px at 96 dpi: the fontSize setting (the
// shell's menus and tooltips), as the 12 px it was drawn at matched its
// default of 17.
int title_tenths()
{
    return std::max(60, ui::Cfg::fontSize().value * 12 / 17);
}

// The header's height (dp): the title's line, 26 at the default size.
int head_dp()
{
    return std::max(20, (title_tenths() * 26 + 60) / 120);
}

// A GDI font kept for its height: the title's and the close glyph's were
// made and deleted at every paint -- each mouse move on a toolbar button
// paints. Made again only when the size asked changes
// (the fontSize setting, another monitor's dpi).
struct KeptFont
{
    HFONT font   = nullptr;
    int   height = 0;
    HFONT get(int h, const wchar_t* face)
    {
        if (!font || h != height)
        {
            if (font)
                ::DeleteObject(font);
            font   = ::CreateFontW(h, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, face);
            height = h;
        }
        return font;
    }
};
KeptFont g_titleFont, g_glyphFont;

// The close button's square, at the top right of the header.
RECT close_rect(HWND hwnd)
{
    RECT rc;
    ::GetClientRect(hwnd, &rc);
    const int s = MulDiv(head_dp(), sized_dpi(::GetDpiForWindow(hwnd)), 96);
    return RECT{ rc.right - s, rc.top, rc.right, rc.top + s };
}

// What a toolbar button lit or changed draws again: the header (a lit
// button's tooltip stands in for the title) and the row of buttons -- not the
// whole preview, which every mouse move from one button to another filled
// and drew anew.
void invalidate_toolbar(HWND hwnd)
{
    RECT rc;
    ::GetClientRect(hwnd, &rc);
    const UINT dpi  = sized_dpi(::GetDpiForWindow(hwnd));
    RECT       head = rc;
    head.bottom     = rc.top + MulDiv(head_dp(), dpi, 96);
    RECT strip      = rc;
    strip.top       = rc.bottom - MulDiv(kStripDp, dpi, 96);
    ::InvalidateRect(hwnd, &head, FALSE);
    ::InvalidateRect(hwnd, &strip, FALSE);
}

// The mouse is on the preview now (as the screen has it: the bar's "left
// the button" can arrive after the preview's first mouse move).
bool mouse_on_preview()
{
    POINT pt{};
    RECT  rc{};
    return g_wnd && ::IsWindowVisible(g_wnd) && ::GetCursorPos(&pt) && ::GetWindowRect(g_wnd, &rc) &&
           ::PtInRect(&rc, pt);
}

// The pointer came onto the preview: its leaving is asked for (WM_MOUSELEAVE
// hides it), and its window shows alone meanwhile (peekOnPreview). Once a
// visit, from whichever notices it first -- the preview's own WM_MOUSEMOVE,
// or hide_soon finding the pointer there already: that one only asked for the
// leave and marked the visit begun, so the move that followed started no peek.
void entered(HWND hwnd)
{
    if (g_tracking)
        return;
    TRACKMOUSEEVENT t{ sizeof t, TME_LEAVE, hwnd, 0 };
    if (!::TrackMouseEvent(&t))
        return;   // not on it after all: asked again at its next move
    g_tracking = true;
    if (ui::Cfg::peekOnPreview())
        if (HWND src = tasks::window_of(g_shown); ::IsWindow(src) && !::IsIconic(src))
            peek(src);
}

void hide_soon()
{
    const int gen = ++g_gen;
    dil::after(hide_ms(), [gen] {
        if (gen != g_gen)
            return;
        if (!mouse_on_preview())
        {
            hide_now();
            return;
        }
        // Kept: its leaving hides it, however the mouse came onto it.
        entered(g_wnd);
    });
}

// What of the preview is at `pt` (client): a toolbar button, the close
// button, or the rest (which switches to the window).
int part_at(HWND hwnd, POINT pt)
{
    if (const int b = button_at(hwnd, pt); b >= 0)
        return b;
    const RECT cr = close_rect(hwnd);
    return ::PtInRect(&cr, pt) ? kClosePart : kBodyPart;
}

LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg)
    {
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    case WM_MOUSEMOVE: {
        if (!g_tracking)
        {
            ++g_gen;   // on the preview: it stays
            entered(hwnd);   // its leave asked for, its window shown alone (peekOnPreview)
        }
        const POINT pt{ (short)LOWORD(lp), (short)HIWORD(lp) };
        const RECT  cr  = close_rect(hwnd);
        const bool  hot = ::PtInRect(&cr, pt) != FALSE;
        if (hot != g_closeHot)
        {
            g_closeHot = hot;
            ::InvalidateRect(hwnd, &cr, FALSE);
        }
        // A toolbar button under the mouse: lit, its tooltip in the title.
        if (const int b = button_at(hwnd, pt); b != g_buttonHot)
        {
            g_buttonHot = b;
            invalidate_toolbar(hwnd);
        }
        return 0;
    }
    case WM_MOUSELEAVE:
        g_tracking = false;
        g_closeHot = false;
        g_pressed  = kNoPart;
        g_buttonHot = -1;
        peek(nullptr);
        if (g_key.empty())   // not back on a button
            hide_soon();
        return 0;
    case WM_LBUTTONDOWN:
        g_pressed = part_at(hwnd, POINT{ (short)LOWORD(lp), (short)HIWORD(lp) });
        return 0;
    case WM_LBUTTONUP: {
        // A click is a press and a release both on the preview, as on any
        // button: a release alone -- the button pressed elsewhere (on a task
        // button, then onto the preview as it came up) -- switched to the
        // window, or closed it on the close button. And both on the same part:
        // pressed on the picture and let go on the close button, the window
        // was closed.
        const POINT pt{ (short)LOWORD(lp), (short)HIWORD(lp) };
        const int   part    = part_at(hwnd, pt);
        const int   pressed = g_pressed;
        g_pressed           = kNoPart;
        if (pressed != part)
            return 0;
        const std::string key = g_shown;
        HWND              src = tasks::window_of(key);
        // A toolbar button: the app told, as Windows' taskbar tells it
        // (WM_COMMAND, THBN_CLICKED and the button's id); the preview stays
        // unless the button asks it to go (THBF_DISMISSONCLICK).
        if (part >= 0 && ::IsWindow(src))
        {
            const auto shown = shown_buttons();
            const Button& btn = *shown[(size_t)part];
            if (btn.flags & (kThbfDisabled | kThbfNonInteractive))
                return 0;
            DWORD pid = 0;
            ::GetWindowThreadProcessId(src, &pid);
            ::AllowSetForegroundWindow(pid);
            const bool dismiss = (btn.flags & kThbfDismissOnClick) != 0;
            ::PostMessageW(src, WM_COMMAND, MAKEWPARAM(btn.id, kThbnClicked), 0);
            if (dismiss)
            {
                g_key.clear();
                ++g_gen;
                hide_now();
            }
            return 0;
        }
        g_key.clear();
        ++g_gen;
        hide_now();
        if (!::IsWindow(src))
            return 0;
        // A hung app's window: its ghost, which answers, is closed
        // (WindowTracker::acting); tasks::switch_to does the same.
        if (part == kClosePart)
            ::PostMessageW(engine::WindowTracker::instance().acting(src), WM_SYSCOMMAND, SC_CLOSE, 0);
        else   // never a minimize: with its own dialog in front, activate() took the click for one
            tasks::switch_to(key);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC         dc = ::BeginPaint(hwnd, &ps);
        RECT        rc;
        ::GetClientRect(hwnd, &rc);
        // The theme's menu colours (settings.cpp's apply_theme, the Look
        // global's menuBg and text): it was always dark, on a light theme too.
        const settings::ThemeColors& th = settings::theme();
        const auto ref = [](uint32_t c) { return RGB((c >> 16) & 0xFF, (c >> 8) & 0xFF, c & 0xFF); };
        HBRUSH bg = ::CreateSolidBrush(ref(th.menuBg));
        ::FillRect(dc, &rc, bg);
        ::DeleteObject(bg);
        const UINT dpi  = sized_dpi(::GetDpiForWindow(hwnd));
        HFONT      font = g_titleFont.get(-MulDiv(title_tenths(), dpi, 960), L"Segoe UI");
        HGDIOBJ old = ::SelectObject(dc, font);
        ::SetBkMode(dc, TRANSPARENT);
        ::SetTextColor(dc, ref(th.text));
        const int pad = MulDiv(8, dpi, 96);
        RECT      tr{ rc.left + pad, rc.top + pad / 2, rc.right - pad, rc.top + MulDiv(head_dp(), dpi, 96) };
        const RECT cr = close_rect(hwnd);
        tr.right      = cr.left;
        // The toolbar: a lit button's tooltip stands in for the title.
        const auto         shownBtns = shown_buttons();
        const std::wstring& head = g_buttonHot >= 0 && (size_t)g_buttonHot < shownBtns.size() &&
                                           !shownBtns[(size_t)g_buttonHot]->tip.empty()
                                       ? shownBtns[(size_t)g_buttonHot]->tip
                                       : g_title;
        ::DrawTextW(dc, head.c_str(), (int)head.size(), &tr, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
        {
            const auto rects = button_rects(hwnd, shownBtns.size());
            // Lit: the menu colour a step toward the text.
            auto mix = [](uint32_t a, uint32_t b, int pct) {
                auto ch = [&](int sh) { return (((a >> sh) & 0xFF) * (100 - pct) + ((b >> sh) & 0xFF) * pct) / 100; };
                return RGB(ch(16), ch(8), ch(0));
            };
            const int icon = MulDiv(16, dpi, 96);
            for (size_t i = 0; i < rects.size(); ++i)
            {
                const Button& b = *shownBtns[i];
                const bool interactive = !(b.flags & (kThbfDisabled | kThbfNonInteractive));
                if (!(b.flags & kThbfNoBackground))
                {
                    HBRUSH br = ::CreateSolidBrush(mix(th.menuBg, th.text, (int)i == g_buttonHot && interactive ? 22 : 9));
                    ::FillRect(dc, &rects[i], br);
                    ::DeleteObject(br);
                }
                if (!b.icon)
                    continue;
                const int x = rects[i].left + (rects[i].right - rects[i].left - icon) / 2;
                const int y = rects[i].top + (rects[i].bottom - rects[i].top - icon) / 2;
                if (b.flags & kThbfDisabled)
                    ::DrawStateW(dc, nullptr, nullptr, (LPARAM)b.icon, 0, x, y, icon, icon, DST_ICON | DSS_DISABLED);
                else
                    ::DrawIconEx(dc, x, y, b.icon, icon, icon, 0, nullptr, DI_NORMAL);
            }
        }
        ::SelectObject(dc, old);   // (the font is kept: g_titleFont)
        // The close button: red under the mouse, as a window's own.
        if (g_closeHot)
        {
            HBRUSH red = ::CreateSolidBrush(RGB(196, 43, 28));
            ::FillRect(dc, &cr, red);
            ::DeleteObject(red);
            ::SetTextColor(dc, RGB(255, 255, 255));   // the cross, white on the red
        }
        HFONT glyphs = g_glyphFont.get(-MulDiv(10, dpi, 96), L"Segoe Fluent Icons");
        old          = ::SelectObject(dc, glyphs);
        RECT gr      = cr;
        const wchar_t cross[] = { 0xE8BB, 0 };   // ChromeClose
        ::DrawTextW(dc, cross, 1, &gr, DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_NOPREFIX);
        ::SelectObject(dc, old);
        ::EndPaint(hwnd, &ps);
        return 0;
    }
    default:
        return ::DefWindowProcW(hwnd, msg, wp, lp);
    }
}

HWND window()
{
    if (g_wnd)
        return g_wnd;
    WNDCLASSW wc{};
    wc.lpfnWndProc   = &wnd_proc;
    wc.hInstance     = ::GetModuleHandleW(nullptr);
    wc.lpszClassName = kClass;
    wc.hCursor       = ::LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
    ::RegisterClassW(&wc);
    g_wnd = ::CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE, kClass,
                              L"winzee thumb", WS_POPUP, 0, 0, 10, 10, nullptr, nullptr, wc.hInstance, nullptr);
    if (!g_wnd)
    {
        // Said once (asked again at the next hover): the preview's every call
        // went to a null window without a word.
        static bool told = false;
        if (!told)
        {
            told = true;
            dil::log_warning("winzee", "thumbs: no preview window (%lu)", ::GetLastError());
        }
        return nullptr;
    }
    // Rounded corners, as Windows 11's own popups.
    const DWM_WINDOW_CORNER_PREFERENCE round = DWMWCP_ROUNDSMALL;
    ::DwmSetWindowAttribute(g_wnd, DWMWA_WINDOW_CORNER_PREFERENCE, &round, sizeof round);
    return g_wnd;
}

void hide_now()
{
    peek(nullptr);
    g_pressed = kNoPart;
    // The visit is over with it. Left to WM_MOUSELEAVE alone, one that never
    // came for a window hidden under the pointer left the next preview with no
    // leave asked for (entered): it would have stayed up.
    g_tracking = false;
    g_closeHot = false;
    if (g_thumb)
    {
        ::DwmUnregisterThumbnail(g_thumb);
        g_thumb = nullptr;
    }
    if (g_wnd)
        ::ShowWindow(g_wnd, SW_HIDE);
    ui::Tasks::set_previewScreen("");   // an auto-hide bar is held no longer (bar.dil autoHideHold)
}

// A window's title as its button has it: the tracker's (whole, kept up to
// date by its events), else asked of the window at any length. Read into a
// 256-character buffer before, a long title was cut, and the two read in
// two places could disagree.
std::wstring title_of(HWND src)
{
    if (const engine::TrackedWindow* w = engine::WindowTracker::instance().find(src))
        return w->title;
    const int    n = ::GetWindowTextLengthW(src);
    std::wstring t(n > 0 ? (size_t)n + 1 : 1, L'\0');
    t.resize((size_t)std::max(0, ::GetWindowTextW(src, t.data(), (int)t.size())));
    return t;
}

// The pointer is on one of the shell's own popups -- a stack's column (its
// entries ask for previews too) -- not on a bar or this preview: that
// popup's rectangle, which the preview goes beside.
bool column_anchor(RECT& out)
{
    POINT pt{};
    if (!::GetCursorPos(&pt))
        return false;
    HWND at   = ::WindowFromPoint(pt);
    HWND root = at ? ::GetAncestor(at, GA_ROOT) : nullptr;
    DWORD pid = 0;
    if (!root || root == g_wnd || !::GetWindowThreadProcessId(root, &pid) || pid != ::GetCurrentProcessId() ||
        is_bar_window(root))
        return false;
    return ::GetWindowRect(root, &out) != FALSE;
}

void show(const std::string& key, const std::string& screen)
{
    // Nothing to show for this button (its place not told yet, its window
    // gone): the preview up for the button before goes, not left standing
    // over this one with that window's title.
    RECT btn{};
    HWND src      = tasks::window_of(key);
    bool inColumn = column_anchor(btn);   // a stack column's entry: beside the column
    // Laid out again for the same entry with the pointer on the preview (its
    // toolbar changed): beside the column it was shown for.
    static RECT        s_column{};
    static std::string s_column_key;
    if (!inColumn && key == s_column_key && g_wnd && ::IsWindowVisible(g_wnd))
    {
        btn      = s_column;
        inColumn = true;
    }
    s_column        = btn;
    s_column_key    = inColumn ? key : std::string();
    g_shownInColumn = inColumn;
    if ((!inColumn && !tasks::button_rect(key, screen, btn)) || !::IsWindow(src))
    {
        hide_now();
        return;
    }
    HWND dst = window();
    if (!dst)
        return;   // no preview window (window() said why)
    if (g_thumb)
    {
        ::DwmUnregisterThumbnail(g_thumb);
        g_thumb = nullptr;
    }
    // DWM's picture of the window. When it gives none (it refused the
    // window, or the source has no size), the preview still comes, with the
    // title alone: with previews on the button has no tooltip
    // (taskbutton.dil), and an icon-only button named nothing at all.
    // The toolbar row stays usable too.
    SIZE srcSize{};
    if (FAILED(::DwmRegisterThumbnail(dst, src, &g_thumb)))
        g_thumb = nullptr;
    else
        ::DwmQueryThumbnailSourceSize(g_thumb, &srcSize);
    if (g_thumb && (srcSize.cx <= 0 || srcSize.cy <= 0))
    {
        ::DwmUnregisterThumbnail(g_thumb);
        g_thumb = nullptr;
    }
    const bool picture = g_thumb != nullptr;

    g_title    = title_of(src);
    g_shown       = key;
    g_shownScreen = screen;
    g_closeHot    = false;
    g_pressed  = kNoPart;   // laid out anew under a press: the same place may be another button

    // Sizes in the button's monitor's pixels.
    HMONITOR    mon = ::MonitorFromRect(&btn, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{ sizeof mi };
    ::GetMonitorInfoW(mon, &mi);
    // Linked, not looked up: Windows 8.1's, and the shell calls Windows 10's
    // GetDpiForWindow directly already (the lookup loaded shcore.dll by hand
    // for nothing).
    UINT dpiX = 96, dpiY = 96;
    if (FAILED(::GetDpiForMonitor(mon, MDT_EFFECTIVE_DPI, &dpiX, &dpiY)))
        dpiX = dpiY = 96;
    dpiX = sized_dpi(dpiX);
    auto px = [&](int dp) { return MulDiv(dp, (int)dpiX, 96); };

    const int maxW   = px(ui::Cfg::thumbnailWidth().value);
    const int maxH   = maxW * 3 / 4;
    const int pad    = px(8);
    const int head   = px(head_dp());
    int tw = 0, th = 0;   // the picture's size; 0 with none (the title alone)
    if (picture)
    {
        double scale = std::min((double)maxW / srcSize.cx, (double)maxH / srcSize.cy);
        scale        = std::min(scale, 1.0);
        tw           = std::max(1, (int)(srcSize.cx * scale));
        th           = std::max(1, (int)(srcSize.cy * scale));
    }
    // The thumbnail toolbar's row under the picture, when the app gave one.
    const size_t nButtons = shown_buttons().size();
    const int    strip    = nButtons ? px(kStripDp) : 0;
    g_buttonHot           = -1;
    // Without a picture: wide enough for a title to read.
    const int minW = picture ? px(120) : std::max(px(120), std::min(maxW, px(240)));
    int       w    = std::max({ tw, minW, (int)nButtons * px(kButtonDp + kButtonGapDp) }) + 2 * pad;
    int       h    = th + head + (picture ? pad : pad / 2) + strip;

    // Out from the bar: away from the monitor edge the button is nearest.
    const RECT& m   = mi.rcMonitor;
    const int   gap = px(std::max(2, ui::Cfg::menuGap().value));
    const int   dT  = btn.top - m.top, dB = m.bottom - btn.bottom;
    const int   dL  = btn.left - m.left, dR = m.right - btn.right;
    const int   cx  = (btn.left + btn.right) / 2, cy = (btn.top + btn.bottom) / 2;
    int         x = cx - w / 2, y = cy - h / 2;
    const int   nearest = std::min(std::min(dT, dB), std::min(dL, dR));
    if (inColumn)
    {
        // Beside the column, level with the entry under the pointer: to its
        // right (left when there is no room) for a column standing up from a
        // top or bottom bar, under it (over it) for one lying along a side bar.
        POINT pt{};
        ::GetCursorPos(&pt);
        if (btn.bottom - btn.top >= btn.right - btn.left)
        {
            x = btn.right + gap <= m.right - w ? btn.right + gap : btn.left - gap - w;
            y = pt.y - h / 2;
        }
        else
        {
            y = btn.bottom + gap <= m.bottom - h ? btn.bottom + gap : btn.top - gap - h;
            x = pt.x - w / 2;
        }
    }
    else if (nearest == dT)
        y = btn.bottom + gap;
    else if (nearest == dB)
        y = btn.top - gap - h;
    else if (nearest == dL)
        x = btn.right + gap;
    else
        x = btn.left - gap - w;
    // Kept on the monitor. Its size first: a preview wider or taller than the
    // monitor (a large thumbnailWidth on a small or portrait screen) made
    // std::clamp's bounds cross, which it does not allow.
    w = std::min(w, (int)(m.right - m.left));
    h = std::min(h, (int)(m.bottom - m.top));
    x = std::clamp(x, (int)m.left, (int)m.right - w);
    y = std::clamp(y, (int)m.top, (int)m.bottom - h);
    ::SetWindowPos(dst, HWND_TOPMOST, x, y, w, h, SWP_NOACTIVATE);
    if (picture)
    {
        // The picture shrunk to what is left, its shape kept.
        const double fit = std::min({ 1.0, (double)std::max(1, w - 2 * pad) / tw,
                                      (double)std::max(1, h - head - pad - strip) / th });
        tw = std::max(1, (int)(tw * fit));
        th = std::max(1, (int)(th * fit));
        DWM_THUMBNAIL_PROPERTIES p{};
        p.dwFlags               = DWM_TNP_RECTDESTINATION | DWM_TNP_VISIBLE | DWM_TNP_SOURCECLIENTAREAONLY | DWM_TNP_OPACITY;
        p.rcDestination         = RECT{ (w - tw) / 2, head, (w - tw) / 2 + tw, head + th };
        p.fVisible              = TRUE;
        p.fSourceClientAreaOnly = FALSE;
        p.opacity               = 255;
        ::DwmUpdateThumbnailProperties(g_thumb, &p);
    }
    ::InvalidateRect(dst, nullptr, TRUE);
    ::ShowWindow(dst, SW_SHOWNOACTIVATE);
    // Up: its bar, when it hides by itself, stays while it is. The preview
    // is no popup of DIL's, which the bar would stay for on its own: the bar
    // went from under it while the pointer was on it.
    ui::Tasks::set_previewScreen(screen);
}

} // namespace

void hover(const std::string& key, const std::string& screen)
{
    if (!ui::Cfg::showThumbnails())
        return;
    const bool shown = g_wnd && ::IsWindowVisible(g_wnd);
    g_key            = key;
    g_screen         = screen;
    const int gen    = ++g_gen;
    // From one button to the next while one shows: straight over.
    dil::after(shown ? 0 : show_ms(), [gen] {
        if (gen == g_gen && !g_key.empty())
            show(g_key, g_screen);
    });
}

void unhover(const std::string& key)
{
    if (key != g_key)
        return;
    g_key.clear();
    hide_soon();   // unless the mouse goes onto the preview
}

void hide()
{
    g_key.clear();
    ++g_gen;
    hide_now();
}

void windows_changed()
{
    if (!g_wnd || !::IsWindowVisible(g_wnd))
        return;
    HWND src = tasks::window_of(g_shown);
    // Its window closed under it -- or left the bars and is still open (hidden
    // to the tray, on another desktop now): there is no button it belongs to.
    // Or its button alone left the bar, the window still tracked: gone into a
    // stack, or to another monitor's bar. The button went without saying the
    // pointer left it, and the preview stayed up over whatever came there.
    // (tasks.cpp drops a button's place as its row
    // goes, before this.)
    RECT at{};
    if (!::IsWindow(src) || !engine::WindowTracker::instance().find(src) ||
        (!g_shownInColumn && !tasks::button_rect(g_shown, g_shownScreen, at)))
    {
        // (The pointer on another button by now: that one's preview still comes.)
        if (g_key.empty() || g_key == g_shown)
            hide();
        else
            hide_now();
        return;
    }
    if (std::wstring title = title_of(src); g_title != title)
    {
        g_title = std::move(title);
        ::InvalidateRect(g_wnd, nullptr, FALSE);
    }
}

bool has_buttons(HWND hwnd) { return g_buttons.count(hwnd) != 0; }

void reset()
{
    for (auto& [hwnd, buttons] : g_buttons)
        free_buttons(buttons);
    g_buttons.clear();
    g_buttonHot = -1;
    // A preview that is up: laid out again, without its row.
    if (g_wnd && ::IsWindowVisible(g_wnd) && !g_shown.empty())
        show(g_shown, g_shownScreen);
}

void on_buttons(const IpcThumbButtons& rec)
{
    // Copied now: winzee.dll's icons go once its WM_COPYDATA returns.
    std::vector<Button> got;
    for (uint32_t i = 0; i < rec.count && i < kIpcMaxThumbButtons; ++i)
    {
        const IpcThumbButton& b = rec.buttons[i];
        Button                x;
        x.id    = b.id;
        x.flags = b.flags;
        x.icon  = b.icon ? ::CopyIcon((HICON)(uintptr_t)b.icon) : nullptr;
        x.tip.assign(b.tip, wcsnlen(b.tip, std::size(b.tip)));
        got.push_back(std::move(x));
    }
    const HWND hwnd = IpcHwnd(rec.hwnd);
    dil::post([hwnd, got = std::move(got)]() mutable {
        const bool   up     = g_wnd && ::IsWindowVisible(g_wnd) && tasks::window_of(g_shown) == hwnd;
        const size_t before = up ? shown_buttons().size() : 0;
        auto it = g_buttons.find(hwnd);
        if (it != g_buttons.end())
            free_buttons(it->second);
        if (got.empty())
            g_buttons.erase(hwnd);
        else
            g_buttons[hwnd] = std::move(got);
        if (!up)
            return;
        // Its preview up: as many buttons drawn as before (a player's play
        // button turned to pause, a tip changed) -- drawn again where they
        // are. It was laid out anew, its DWM thumbnail registered again, at
        // every such change. The row came, went or changed in
        // size: laid out again.
        if (shown_buttons().size() == before)
        {
            if (g_buttonHot >= (int)before)
                g_buttonHot = -1;
            invalidate_toolbar(g_wnd);
        }
        else
            show(g_shown, g_shownScreen);
    });
}

} // namespace thumbs
} // namespace wz
