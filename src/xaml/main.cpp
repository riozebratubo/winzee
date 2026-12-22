// winzee_xaml.dll: winzee inside ShellExperienceHost, the Notification
// Center's process (Win+N), to open it by winzee's bar (decided:
// it follows neither TaskbarLocation nor Explorer's taskbar; winzee gets it
// to the top by changing its XAML layout).
//
// How it gets there: XAML Diagnostics -- the interface Visual Studio's Live
// Visual Tree uses. InitializeXamlDiagnosticsEx(pid, this DLL, CLSID_WinzeeTap)
// has Windows.UI.Xaml load this DLL into the process and create the TAP below
// (DllGetClassObject); its SetSite hands over IXamlDiagnostics, through which
// the visual tree is watched (IVisualTreeServiceCallback2).
//
// What it does: the Notification Center's content laid out by a top bar
// (ApplyLayout, below), Windows' own put back otherwise. Its log is off
// (WZ_XAML_LOG).

#include <windows.h>
#include <corewindow.h>   // ICoreWindowInterop
#include <dwmapi.h>
#include <ocidl.h>
#include <xamlom.h>

// windows.h's GetCurrentTime macro breaks C++/WinRT's XAML animation headers.
#undef GetCurrentTime

#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.UI.Core.h>
#include <winrt/Windows.UI.Xaml.h>
#include <winrt/Windows.UI.Xaml.Controls.h>
#include <winrt/Windows.UI.Xaml.Media.h>

#include <MinHook.h>

#include <atomic>
#include <vector>
#include <cmath>
#include <cstdio>

namespace wf  = winrt::Windows::Foundation;
namespace wux = winrt::Windows::UI::Xaml;

namespace {

// {6E1B2C4A-8D3F-4B7E-9A51-3C2D7F0E8B14}
constexpr CLSID CLSID_WinzeeTap = { 0x6e1b2c4a, 0x8d3f, 0x4b7e, { 0x9a, 0x51, 0x3c, 0x2d, 0x7f, 0x0e, 0x8b, 0x14 } };

HMODULE g_module = nullptr;

// The log, off: the layout was written at every opening of
// the Notification Center, in a process that lives for days, and the file
// only ever grew. Set WZ_XAML_LOG to 1 to have it again (and the layout's
// description, DescribeLayout, which only feeds it).
#ifndef WZ_XAML_LOG
#define WZ_XAML_LOG 0
#endif

#if WZ_XAML_LOG
// winzee_xaml.log is moved to winzee_xaml.log.1 (the one before dropped) once
// it is past this.
constexpr LONGLONG kLogMaxBytes = 1024 * 1024;
#endif

// The debug output, and a file: debug output from inside an app container
// (ShellExperienceHost) never reaches a reader outside it (its named objects
// are its own), so each line also goes to winzee_xaml.log in the process's
// temp folder -- for ShellExperienceHost,
// %LOCALAPPDATA%\Packages\Microsoft.Windows.ShellExperienceHost_cw5n1h2txyewy\AC\Temp.
void Log(const wchar_t* fmt, ...)
{
#if !WZ_XAML_LOG
    (void)fmt;
    return;
#else
    wchar_t buf[512];
    SYSTEMTIME t;
    GetLocalTime(&t);
    int     n = swprintf_s(buf, L"%02u:%02u:%02u.%03u [winzee] xaml: ", t.wHour, t.wMinute, t.wSecond,
                           t.wMilliseconds);
    va_list ap;
    va_start(ap, fmt);
    _vsnwprintf_s(buf + n, _countof(buf) - n - 2, _TRUNCATE, fmt, ap);
    va_end(ap);
    wcscat_s(buf, L"\n");
    OutputDebugStringW(buf);

    static wchar_t path[MAX_PATH] = {};
    if (!path[0]) {
        DWORD len = GetTempPathW(MAX_PATH, path);
        if (!len || len > MAX_PATH - 20)
            return;
        wcscat_s(path, L"winzee_xaml.log");
    }
    // Lines come from several UI threads: one at a time, the size check and
    // the move with them.
    static SRWLOCK lock = SRWLOCK_INIT;
    AcquireSRWLockExclusive(&lock);
    WIN32_FILE_ATTRIBUTE_DATA fa{};
    if (GetFileAttributesExW(path, GetFileExInfoStandard, &fa) &&
        (((LONGLONG)fa.nFileSizeHigh << 32) | fa.nFileSizeLow) > kLogMaxBytes) {
        wchar_t old[MAX_PATH + 4];
        swprintf_s(old, L"%s.1", path);
        MoveFileExW(path, old, MOVEFILE_REPLACE_EXISTING);
    }
    HANDLE f = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f != INVALID_HANDLE_VALUE) {
        char  utf8[1024];
        int   bytes = WideCharToMultiByte(CP_UTF8, 0, buf, -1, utf8, sizeof utf8, nullptr, nullptr);
        DWORD wrote = 0;
        if (bytes > 1)
            WriteFile(f, utf8, bytes - 1, &wrote, nullptr);
        CloseHandle(f);
    }
    ReleaseSRWLockExclusive(&lock);
#endif
}

// ---- The composition diagnostics kept off
//
// XAML's composition diagnostics rebuild a process-wide visual walker without
// locking whenever a DirectComposition visual is added: two UI threads doing
// so corrupt the heap. They are skipped when
// HKLM\Software\Microsoft\XAML\Debug\DisableCompositionDiag is 1, read once,
// from within AdviseVisualTreeChange -- so only that one read, on the thread
// advising, is answered 1.
thread_local bool g_advising = false;

using RegOpenKeyExW_t    = decltype(&RegOpenKeyExW);
using RegQueryValueExW_t = decltype(&RegQueryValueExW);
RegOpenKeyExW_t    Original_RegOpenKeyExW    = nullptr;
RegQueryValueExW_t Original_RegQueryValueExW = nullptr;

LSTATUS WINAPI Hooked_RegOpenKeyExW(HKEY key, LPCWSTR sub, DWORD options, REGSAM sam, PHKEY out)
{
    LSTATUS r = Original_RegOpenKeyExW(key, sub, options, sam, out);
    if (r == ERROR_SUCCESS || !g_advising || key != HKEY_LOCAL_MACHINE || !sub ||
        _wcsicmp(sub, L"Software\\Microsoft\\XAML\\Debug") != 0)
        return r;
    // The key usually does not exist, and the value is only read from an
    // opened key: one that exists is handed out.
    return Original_RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"Software\\Microsoft", options, sam, out);
}

LSTATUS WINAPI Hooked_RegQueryValueExW(HKEY key, LPCWSTR name, LPDWORD reserved, LPDWORD type, LPBYTE data,
                                       LPDWORD cb)
{
    if (!g_advising || !name || _wcsicmp(name, L"DisableCompositionDiag") != 0)
        return Original_RegQueryValueExW(key, name, reserved, type, data, cb);
    if (type)
        *type = REG_DWORD;
    if (data && (!cb || *cb < sizeof(DWORD))) {
        if (cb)
            *cb = sizeof(DWORD);
        return ERROR_MORE_DATA;
    }
    if (data)
        *reinterpret_cast<DWORD*>(data) = 1;
    if (cb)
        *cb = sizeof(DWORD);
    return ERROR_SUCCESS;
}

bool HookRegistryOnce()
{
    static std::atomic<int> state{ 0 };   // 0 not yet, 1 hooked, 2 failed
    int expected = 0;
    if (!state.compare_exchange_strong(expected, 3))
        return state.load() == 1;
    MH_STATUS s = MH_Initialize();
    bool ok = (s == MH_OK || s == MH_ERROR_ALREADY_INITIALIZED) &&
              MH_CreateHookApi(L"kernelbase.dll", "RegOpenKeyExW", reinterpret_cast<LPVOID>(&Hooked_RegOpenKeyExW),
                               reinterpret_cast<LPVOID*>(&Original_RegOpenKeyExW)) == MH_OK &&
              MH_CreateHookApi(L"kernelbase.dll", "RegQueryValueExW",
                               reinterpret_cast<LPVOID>(&Hooked_RegQueryValueExW),
                               reinterpret_cast<LPVOID*>(&Original_RegQueryValueExW)) == MH_OK &&
              MH_EnableHook(MH_ALL_HOOKS) == MH_OK;
    state.store(ok ? 1 : 2);
    return ok;
}

// ---- Layout facts (milestone 2a): how the Notification Center lays itself
// out on this screen, logged after each layout of its RootContent (only with
// the log on, WZ_XAML_LOG).

#if WZ_XAML_LOG
const wchar_t* AlignName(wux::VerticalAlignment a)
{
    switch (a) {
    case wux::VerticalAlignment::Top: return L"Top";
    case wux::VerticalAlignment::Center: return L"Center";
    case wux::VerticalAlignment::Bottom: return L"Bottom";
    default: return L"Stretch";
    }
}

void Describe(const wchar_t* what, wux::FrameworkElement const& fe)
{
    if (!fe)
        return;
    const auto m  = fe.Margin();
    wf::Point  at{ 0, 0 };
    try {
        at = fe.TransformToVisual(nullptr).TransformPoint(wf::Point{ 0, 0 });
    } catch (...) {
    }
    // A render transform's vertical move, when it has one (an open animation's).
    double      moveY = 0;
    const wchar_t* transform = L"";
    if (auto rt = fe.RenderTransform()) {
        if (auto tt = rt.try_as<wux::Media::TranslateTransform>()) {
            moveY     = tt.Y();
            transform = L", translate y ";
        } else if (auto ct = rt.try_as<wux::Media::CompositeTransform>()) {
            moveY     = ct.TranslateY();
            transform = L", composite y ";
        }
    }
    Log(L"  %s: y %.0f, %.0f x %.0f, valign %s, margin %.0f,%.0f,%.0f,%.0f, row %d, height %s%.0f, max %.0f%s%s",
        what, at.Y, fe.ActualWidth(), fe.ActualHeight(), AlignName(fe.VerticalAlignment()), m.Left, m.Top, m.Right,
        m.Bottom, wux::Controls::Grid::GetRow(fe), std::isnan(fe.Height()) ? L"auto " : L"",
        std::isnan(fe.Height()) ? 0.0 : fe.Height(), fe.MaxHeight(), transform,
        *transform ? std::to_wstring(moveY).c_str() : L"");
}

// The element named `name` below `root` (depth first), or null.
wux::FrameworkElement FindDescendant(wux::DependencyObject const& root, const wchar_t* name)
{
    const int n = wux::Media::VisualTreeHelper::GetChildrenCount(root);
    for (int i = 0; i < n; ++i) {
        auto child = wux::Media::VisualTreeHelper::GetChild(root, i);
        if (auto fe = child.try_as<wux::FrameworkElement>(); fe && fe.Name() == name)
            return fe;
        if (auto found = FindDescendant(child, name))
            return found;
    }
    return nullptr;
}

// The calendar's own elements, down from its grid: what draws outside it.
void DescribeCalendar(wux::FrameworkElement const& cal)
{
    if (!cal)
        return;
    Describe(L"CalendarCenterGrid", cal);
    const int n = wux::Media::VisualTreeHelper::GetChildrenCount(cal);
    for (int i = 0; i < n; ++i)
        if (auto c = wux::Media::VisualTreeHelper::GetChild(cal, i).try_as<wux::FrameworkElement>())
            Describe((L"  child " + std::to_wstring(i) + L" " + std::wstring(winrt::get_class_name(c))).c_str(), c);
    Describe(L"  ClockCalendarView", FindDescendant(cal, L"ClockCalendarView"));
    Describe(L"  CalendarSection", FindDescendant(cal, L"CalendarSection"));
    Describe(L"  CalendarControlScrollViewer", FindDescendant(cal, L"CalendarControlScrollViewer"));
}
#endif

wux::FrameworkElement FindChild(wux::FrameworkElement const& parent, const wchar_t* name)
{
    if (auto panel = parent.try_as<wux::Controls::Panel>())
        for (auto const& c : panel.Children())
            if (auto fe = c.try_as<wux::FrameworkElement>(); fe && fe.Name() == name)
                return fe;
    return nullptr;
}

#if WZ_XAML_LOG
// The real window behind the XAML window: its rect, its region and DWM's
// bounds, in physical pixels (content above where Windows' own
// layout puts it was not drawn, with no XAML clip doing it).
void DescribeHwnd()
{
    HWND hwnd = nullptr;
    try {
        auto interop = wux::Window::Current().CoreWindow().as<ICoreWindowInterop>();
        interop->get_WindowHandle(&hwnd);
    } catch (...) {
    }
    if (!hwnd) {
        Log(L"  hwnd: none");
        return;
    }
    RECT r{}, g{}, ext{};
    GetWindowRect(hwnd, &r);
    const int rgn = GetWindowRgnBox(hwnd, &g);
    DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &ext, sizeof ext);
    wchar_t cls[64] = {};
    GetClassNameW(hwnd, cls, 64);
    HWND owner = GetWindow(hwnd, GW_OWNER), parent = GetAncestor(hwnd, GA_PARENT);
    Log(L"  hwnd %p [%s]: (%ld,%ld)-(%ld,%ld), region %s (%ld,%ld)-(%ld,%ld), dwm (%ld,%ld)-(%ld,%ld), visible %d, "
        L"parent %p, owner %p, dpi %u",
        hwnd, cls, r.left, r.top, r.right, r.bottom, rgn == ERROR ? L"none" : L"", g.left, g.top, g.right, g.bottom,
        ext.left, ext.top, ext.right, ext.bottom, IsWindowVisible(hwnd), parent, owner, GetDpiForWindow(hwnd));
}

void DescribeLayout(wux::FrameworkElement const& rootContent)
{
    try {
        const auto b = wux::Window::Current().Bounds();
        Log(L"layout: window %.0f,%.0f %.0f x %.0f", b.X, b.Y, b.Width, b.Height);
        DescribeHwnd();
        if (auto rootGrid = wux::Media::VisualTreeHelper::GetParent(rootContent).try_as<wux::FrameworkElement>())
            Describe(L"RootGrid", rootGrid);
        Describe(L"RootContent", rootContent);
        if (auto grid = rootContent.try_as<wux::Controls::Grid>()) {
            int i = 0;
            for (auto const& r : grid.RowDefinitions()) {
                const auto h = r.Height();
                Log(L"  RootContent row %d: %s %.0f (actual %.0f)", i++,
                    h.GridUnitType == wux::GridUnitType::Auto ? L"Auto"
                    : h.GridUnitType == wux::GridUnitType::Star ? L"Star" : L"Pixel",
                    h.Value, r.ActualHeight());
            }
            if (i == 0)
                Log(L"  RootContent: no rows");
        }
        Describe(L"NotificationCenterGrid", FindChild(rootContent, L"NotificationCenterGrid"));
        DescribeCalendar(FindChild(rootContent, L"CalendarCenterGrid"));
    } catch (...) {
        Log(L"layout: error 0x%08X", winrt::to_hresult());
    }
}
#endif

// ---- The Notification Center by a top bar
//
// As Windows lays it out (logged, build 26300): the window spans
// the screen's height below the bar; its RootContent grid has row 0 Star
// (the notifications, NotificationCenterGrid, VerticalAlignment Bottom) and
// row 1 Auto (the calendar, CalendarCenterGrid) -- everything sits at the
// bottom. Mirrored (the top layout): the calendar in row 0, sized to itself,
// by the bar; the notifications in row 1, taking the rest, from its top; and
// RootGrid's gap from the edge (8 at the top, 0 by the taskbar) swapped. No
// sizes or margins tied to the screen.
//
// Which one is wanted is read from the window's region, the band Windows
// lets it draw in: winzee.dll in Explorer, where Windows sets it, sets it
// mirrored -- a band from the top -- while winzee's bar is at the top and
// Windows' Notification Center is to follow it (src/core/notification_center.h);
// otherwise it is Windows' own band at the bottom, and Windows' own layout
// is put back. No other channel into this app container is needed.

// Windows' own values, kept the first time the top layout is applied.
struct Original
{
    bool                      kept = false;
    wux::GridLength           row0{}, row1{};
    int                       calRow = 1, ncRow = 0;
    wux::VerticalAlignment    ncAlign = wux::VerticalAlignment::Bottom;
    wux::Thickness            rootMargin{};
};
// One per UI thread, as the handlers below: each window's thread has its own
// tree, and shared, one's "kept" stood for another's (and raced with it).
thread_local Original g_original;

enum class Band { Unknown, Top, Bottom };

// The band the window's region gives it: from its top (winzee's mirror) or at
// its bottom (Windows' own).
Band RegionBand()
{
    HWND hwnd = nullptr;
    try {
        wux::Window::Current().CoreWindow().as<ICoreWindowInterop>()->get_WindowHandle(&hwnd);
    } catch (...) {
    }
    if (!hwnd)
        return Band::Unknown;
    HRGN rgn = CreateRectRgn(0, 0, 0, 0);
    if (!rgn)
        return Band::Unknown;   // no GDI object to read it into (the process at its limit)
    RECT box{}, wr{};
    Band band = Band::Unknown;
    if (GetWindowRgn(hwnd, rgn) != ERROR && GetRgnBox(rgn, &box) != ERROR && GetWindowRect(hwnd, &wr)) {
        const LONG h = wr.bottom - wr.top;
        if (box.top == 0 && box.bottom < h)
            band = Band::Top;
        else if (box.top > 0 && box.bottom == h)
            band = Band::Bottom;
    }
    DeleteObject(rgn);
    return band;
}

void ApplyLayout(wux::FrameworkElement const& rootContent)
{
    try {
        auto grid = rootContent.try_as<wux::Controls::Grid>();
        auto nc   = FindChild(rootContent, L"NotificationCenterGrid");
        auto cal  = FindChild(rootContent, L"CalendarCenterGrid");
        auto rootGrid = wux::Media::VisualTreeHelper::GetParent(rootContent).try_as<wux::FrameworkElement>();
        if (!grid || !nc || !cal || !rootGrid || grid.RowDefinitions().Size() != 2) {
            Log(L"layout: not the expected tree (grid %d, notifications %d, calendar %d)", grid != nullptr,
                nc != nullptr, cal != nullptr);
            return;
        }
        auto       rows = grid.RowDefinitions();
        const Band band = RegionBand();
        if (band == Band::Top) {
            if (!g_original.kept) {
                g_original = Original{ true, rows.GetAt(0).Height(), rows.GetAt(1).Height(),
                                       wux::Controls::Grid::GetRow(cal), wux::Controls::Grid::GetRow(nc),
                                       nc.VerticalAlignment(), rootGrid.Margin() };
            }
            rows.GetAt(0).Height(wux::GridLengthHelper::Auto());
            rows.GetAt(1).Height(wux::GridLength{ 1.0, wux::GridUnitType::Star });
            wux::Controls::Grid::SetRow(cal, 0);
            wux::Controls::Grid::SetRow(nc, 1);
            nc.VerticalAlignment(wux::VerticalAlignment::Top);
            const auto m = g_original.rootMargin;
            rootGrid.Margin(wux::Thickness{ m.Left, m.Bottom, m.Right, m.Top });
            Log(L"layout: by a top bar");
        } else if (band == Band::Bottom && g_original.kept) {
            rows.GetAt(0).Height(g_original.row0);
            rows.GetAt(1).Height(g_original.row1);
            wux::Controls::Grid::SetRow(cal, g_original.calRow);
            wux::Controls::Grid::SetRow(nc, g_original.ncRow);
            nc.VerticalAlignment(g_original.ncAlign);
            rootGrid.Margin(g_original.rootMargin);
            g_original.kept = false;
            Log(L"layout: Windows' own put back");
        }
    } catch (...) {
        Log(L"layout: error 0x%08X", winrt::to_hresult());
    }
}

// ---- The tree watcher
//
// The diagnostics keep a reference to every element they report until it is
// let go (IXamlDiagnosticsTestHooks::UnregisterInstance, undocumented: not in
// xamlom.h). ShellExperienceHost lives for days
// and notifications come and go: each reported element is let go again,
// queued until the walk reporting it is over (released from inside it, the
// walk still visits it).
constexpr GUID IID_IXamlDiagnosticsTestHooks = { 0x735941a2, 0x3ee3, 0x495a,
                                                 { 0x8d, 0xa9, 0x97, 0x26, 0x27, 0x00, 0x30, 0x75 } };
struct IXamlDiagnosticsTestHooks : IUnknown
{
    virtual HRESULT STDMETHODCALLTYPE UnregisterInstance(InstanceHandle handle) = 0;
    virtual HRESULT STDMETHODCALLTYPE TryGetDispatcherQueueForObject(InstanceHandle handle, void** queue) = 0;
};

struct VisualTreeWatcher : winrt::implements<VisualTreeWatcher, IVisualTreeServiceCallback2, winrt::non_agile>
{
    explicit VisualTreeWatcher(winrt::com_ptr<IXamlDiagnostics> diag) : m_diag(std::move(diag))
    {
        if (FAILED(m_diag->QueryInterface(IID_IXamlDiagnosticsTestHooks, m_hooks.put_void())))
            Log(L"IXamlDiagnosticsTestHooks unavailable: reported elements stay referenced");
    }

    // AdviseVisualTreeChange from the thread SetSite was called on hung the
    // app at times: from a thread of its own.
    void Advise()
    {
        AddRef();
        HANDLE t = CreateThread(
            nullptr, 0,
            [](LPVOID p) -> DWORD {
                auto* self = static_cast<VisualTreeWatcher*>(p);
                // try_as: `as` throws, and nothing on this thread catches it
                // -- that ends ShellExperienceHost.
                auto  service = self->m_diag.try_as<IVisualTreeService3>();
                if (!service) {
                    Log(L"no IVisualTreeService3: the tree is not watched");
                    self->Release();
                    return 0;
                }
                g_advising    = true;
                HRESULT hr    = service->AdviseVisualTreeChange(self);
                g_advising    = false;
                Log(L"AdviseVisualTreeChange: 0x%08X", hr);
                self->Release();
                return 0;
            },
            this, 0, nullptr);
        if (t)
            CloseHandle(t);
        else
            Release();
    }

    void Unadvise()
    {
        if (auto service = m_diag.try_as<IVisualTreeService3>())
            service->UnadviseVisualTreeChange(this);
    }

    // The elements reported on this thread, let go once its dispatcher is
    // free again (after the walk that reported them).
    static inline thread_local std::vector<InstanceHandle> t_release;
    static inline thread_local bool                        t_releaseDue = false;

    void QueueRelease(InstanceHandle h, wf::IInspectable const& onThreadOf)
    {
        if (!h || !m_hooks)
            return;
        t_release.push_back(h);
        if (t_releaseDue)
            return;
        auto dobj = onThreadOf.try_as<wux::DependencyObject>();
        if (!dobj)
            return;   // let go with the next one queued on this thread
        winrt::com_ptr<IXamlDiagnosticsTestHooks> hooks = m_hooks;
        dobj.Dispatcher().RunAsync(winrt::Windows::UI::Core::CoreDispatcherPriority::Low, [hooks] {
            auto handles = std::move(t_release);
            t_release.clear();
            t_releaseDue = false;
            for (auto h : handles)
                hooks->UnregisterInstance(h);
        });
        // Due once it is queued (it never runs inside RunAsync): set before,
        // a RunAsync that threw -- a window closing -- left it set for good,
        // and nothing of this thread's was let go again.
        t_releaseDue = true;
    }

    HRESULT STDMETHODCALLTYPE OnVisualTreeChange(ParentChildRelation relation, VisualElement element,
                                                 VisualMutationType mutation) noexcept override
    {
        try {
            if (mutation == Remove) {
                wf::IInspectable gone;
                if (SUCCEEDED(m_diag->GetIInspectableFromHandle(
                        element.Handle, reinterpret_cast<::IInspectable**>(winrt::put_abi(gone)))))
                    QueueRelease(element.Handle, gone);
                return S_OK;
            }
            if (mutation != Add)
                return S_OK;
            wf::IInspectable obj;
            if (FAILED(m_diag->GetIInspectableFromHandle(element.Handle,
                                                         reinterpret_cast<::IInspectable**>(winrt::put_abi(obj)))))
                return S_OK;
            QueueRelease(element.Handle, obj);
            QueueRelease(relation.Parent, obj);
            std::wstring name;
            auto         fe = obj.try_as<wux::FrameworkElement>();
            if (fe)
                name = fe.Name().c_str();
            // The Notification Center's content: laid out by its window's
            // region now (queued: after the layout under way) and each time
            // the window is shown -- Explorer sets the region before showing
            // it; the page is kept between openings. A weak reference: the
            // handlers must not keep it.
            if (fe && name == L"RootContent") {
                winrt::weak_ref<wux::FrameworkElement> weak = fe;
                fe.Dispatcher().RunAsync(winrt::Windows::UI::Core::CoreDispatcherPriority::Low, [weak] {
                    if (auto rc = weak.get())
                        ApplyLayout(rc);
                });
                // One handler per window (this thread's), for the content it
                // has now: a RootContent made again took another handler each
                // time, none ever let go -- the last one's is revoked first.
                static thread_local winrt::event_token t_shown{};
                static thread_local bool               t_hasShown = false;
                auto window = wux::Window::Current();
                if (t_hasShown)
                    window.VisibilityChanged(t_shown);
                t_hasShown = true;
                t_shown    = window.VisibilityChanged([weak](auto&&, auto const& e) {
                    if (!e.Visible())
                        return;
                    if (auto rc = weak.get()) {
                        ApplyLayout(rc);
#if WZ_XAML_LOG
                        // What it came to, once laid out (for the log).
                        rc.Dispatcher().RunAsync(winrt::Windows::UI::Core::CoreDispatcherPriority::Low, [weak] {
                            if (auto rc2 = weak.get())
                                DescribeLayout(rc2);
                        });
#endif
                    }
                });
            }

        } catch (...) {
            // Never an error back: the diagnostics stop reporting after one.
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE OnElementStateChanged(InstanceHandle, VisualElementState, LPCWSTR) noexcept override
    {
        return S_OK;
    }

    winrt::com_ptr<IXamlDiagnostics>          m_diag;
    winrt::com_ptr<IXamlDiagnosticsTestHooks> m_hooks;
};

winrt::com_ptr<VisualTreeWatcher> g_watcher;

// ---- The TAP: what InitializeXamlDiagnosticsEx creates in this process

struct WinzeeTap : winrt::implements<WinzeeTap, IObjectWithSite, winrt::non_agile>
{
    HRESULT STDMETHODCALLTYPE SetSite(IUnknown* site) noexcept override
    {
        try {
            if (g_watcher) {
                g_watcher->Unadvise();
                g_watcher = nullptr;
            }
            m_site.copy_from(site);
            if (!site)
                return S_OK;
            // Pinned for the life of the process: its registry hooks, its
            // advise thread and the watcher must never outlive it. (Ours is
            // the only reference, and letting it go unloaded the DLL under
            // its own thread -- ShellExperienceHost crashed in
            // "winzee_xaml.dll_unloaded".)
            HMODULE pinned = nullptr;
            GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                               reinterpret_cast<LPCWSTR>(g_module), &pinned);
            Log(L"in process %lu, attached", GetCurrentProcessId());
            if (!HookRegistryOnce())
                Log(L"no registry hooks: the composition diagnostics stay on");
            g_watcher = winrt::make_self<VisualTreeWatcher>(m_site.as<IXamlDiagnostics>());
            g_watcher->Advise();
            return S_OK;
        } catch (...) {
            return winrt::to_hresult();
        }
    }

    HRESULT STDMETHODCALLTYPE GetSite(REFIID riid, void** out) noexcept override
    {
        if (!out)
            return E_POINTER;
        if (!m_site) {
            *out = nullptr;
            return E_FAIL;
        }
        return m_site->QueryInterface(riid, out);
    }

    winrt::com_ptr<IUnknown> m_site;
};

struct TapFactory : winrt::implements<TapFactory, IClassFactory, winrt::non_agile>
{
    HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown* outer, REFIID riid, void** out) noexcept override
    {
        if (!out)
            return E_POINTER;
        *out = nullptr;
        if (outer)
            return CLASS_E_NOAGGREGATION;
        try {
            return winrt::make<WinzeeTap>().as<IUnknown>()->QueryInterface(riid, out);
        } catch (...) {
            return winrt::to_hresult();
        }
    }

    HRESULT STDMETHODCALLTYPE LockServer(BOOL) noexcept override { return S_OK; }
};

} // namespace

BOOL WINAPI DllMain(HINSTANCE module, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH) {
        g_module = module;
        DisableThreadLibraryCalls(module);
    }
    return TRUE;
}

// Exported through winzee_xaml.def.
STDAPI DllGetClassObject(REFCLSID clsid, REFIID riid, LPVOID* out)
{
    // Inside ShellExperienceHost: a null out-pointer is the caller's error,
    // not a write through null that ends the Notification Center's process.
    if (!out)
        return E_POINTER;
    *out = nullptr;
    if (clsid != CLSID_WinzeeTap)
        return CLASS_E_CLASSNOTAVAILABLE;
    try {
        return winrt::make<TapFactory>().as<IUnknown>()->QueryInterface(riid, out);
    } catch (...) {
        return winrt::to_hresult();
    }
}

// Never: it is pinned once attached (SetSite), and its hooks point into it.
STDAPI DllCanUnloadNow()
{
    return S_FALSE;
}
