# Maczee's "Size" setting (uiScale, 50-250 %) brought to Winzee: the edits, each of which must match once.
# Run from the folder that holds winzee and dil:  python winzee/tools/refactor/port_maczee_size.py
import sys

EDITS = []


def rep(path, old, new, count=1):
    EDITS.append((path, old, new, count))


UI = "winzee/shell/ui/"
SRC = "winzee/shell/src/"

# ---- The setting
rep(UI + "globals.dil", """    // ---- Taskbar
    readonly property BarPosition position""", """    // ---- Taskbar
    // Winzee's own: the size of everything it draws, in tens of percent (10:
    // 100 %, the style's own dp; 12: 120 %). shell.dil makes Theme.desktopScale
    // of it, and native code turns dp into pixels by it (app::dp_px).
    readonly property IntSetting uiScale: IntSetting { value: 10, min: 5, max: 25 }
    readonly property BarPosition position""")

rep(UI + "shell.dil", """    Component.onCompleted: {
        host.applyLook()
""", """    Component.onCompleted: {
        host.applyScale()   // before the bars: they open at their size
        host.applyLook()
""")
rep(UI + "shell.dil", """    property bool  lookDark: Look.dark
""", """
    // Cfg.uiScale (tens of percent): how big a dp is, as Fluent's own
    // desktopScale (0.95 of 1/96 in) times it. DIL reads Theme.desktopScale
    // every frame: the windows, their content and the pointer follow at once.
    property int uiScale: Cfg.uiScale.value
    function applyScale() { Theme.desktopScale = 0.95 * host.uiScale / 10.0 }
    onUiScaleChanged: { host.applyScale() }

    property bool  lookDark: Look.dark
""")

PERCENT = "|".join("%d %%" % p for p in range(50, 251, 10))
rep(SRC + "settings_ui.cpp", """    // ---- Taskbar
    { "thickness", WZ_TR_NOOP("Taskbar"), WZ_TR_NOOP("Thickness"), WZ_TR_NOOP("How tall the bar is, in pixels at 100 % scale.") },
""", """    // ---- Taskbar
    { "uiScale", WZ_TR_NOOP("Taskbar"), WZ_TR_NOOP("Size"), WZ_TR_NOOP("How large Winzee draws everything -- the bars, their icons and text, the menus, the settings -- as a share of its usual size."), WZ_TR_NOOP("%s"), true, nullptr, false, false, 5 },
    { "thickness", WZ_TR_NOOP("Taskbar"), WZ_TR_NOOP("Thickness"), WZ_TR_NOOP("How tall the bar is. It grows with Size.") },
""" % PERCENT)

rep("winzee/README.md", "- Per-monitor DPI aware\n",
    "- Per-monitor DPI aware\n- Size from 50 % to 250 %, plus its own thickness, button widths and icon sizes\n")

# ---- The .dil: what is told or placed in pixels, again at another scale
rep(UI + "bar.dil", """    onFloatThickChanged: { bar.placeFloating() }
""", """    onFloatThickChanged: { bar.placeFloating() }
    // ...and as the scale changes (Cfg.uiScale): its window keeps its pixels.
    property real floatRatio: Screen.devicePixelRatio
    onFloatRatioChanged: { bar.placeFloating() }
""")
RATIO = """%(i)s// The scale changed (Cfg.uiScale): the same dp are other pixels.
%(i)sproperty real ratio: Screen.devicePixelRatio
%(i)sonRatioChanged: { %(id)s.tellPlace() }
"""
rep(UI + "bar.dil", """            onTickChanged: { trayChevron.tellPlace() }
""", """            onTickChanged: { trayChevron.tellPlace() }
""" + RATIO % {"i": " " * 12, "id": "trayChevron"})
rep(UI + "traybutton.dil", """    onTickChanged: { btn.tellPlace() }
""", """    onTickChanged: { btn.tellPlace() }
""" + RATIO % {"i": " " * 4, "id": "btn"})
rep(UI + "taskbutton.dil", """    onRowAtChanged: { btn.tellPlace() }
""", """    onRowAtChanged: { btn.tellPlace() }
""" + RATIO % {"i": " " * 4, "id": "btn"})

# ---- app: dp_px, the floating bar
rep(SRC + "app.h", """#include <string>

namespace wz {
namespace app {
""", """#include <string>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace wz {
namespace app {

// Pixels per dp in `h`, one of Winzee's windows (null: at the system's DPI):
// its monitor's scale times Theme.desktopScale (shell.dil sets it from
// Cfg.uiScale), as DIL draws in it.
double dp_px(HWND h);
""")
rep(SRC + "app.h", """// reach its window. `ratio`: the bar's px per dp (Screen.devicePixelRatio).
""", """// reach its window. Its px per dp are dp_px's; `ratio` is not used.
""")
rep(SRC + "app.cpp", """#include "dil/runtime/dil_app_window.h"
""", """#include "dil/runtime/dil_app_window.h"
#include "dil/support/dil_desktop.h"   // desktop_factor (dp_px)
""")
rep(SRC + "app.cpp", """void place_floating_bar(const std::string& screen, double ratio)
{
""", """double dp_px(HWND h)
{
    const UINT dpi = h ? ::GetDpiForWindow(h) : ::GetDpiForSystem();
    return (dpi ? dpi / 96.0 : 1.0) * dil::desktop::desktop_factor();
}

void place_floating_bar(const std::string& screen, double ratio)
{
""")
rep(SRC + "app.cpp", """    const double r     = ratio > 0 ? ratio : 1.0;
""", """    const double r     = dp_px(h);
""")
rep(SRC + "app.cpp", """    // Saved on a monitor of another scale than the one it was made on (the
    // primary): `ratio` was that one's, and the bar came up too short or too
    // long there until it was next dragged. Sized by the scale it has now, as
    // a drag's end does.
    const double now = ::GetDpiForWindow(h) / 96.0;
""", """    // Saved on a monitor of another scale than the one it was made on (the
    // primary): `r` was that one's, and the bar came up too short or too
    // long there until it was next dragged. Sized by the scale it has now, as
    // a drag's end does.
    const double now = dp_px(h);
""")
rep(SRC + "app.cpp", """    const double r = ratio > 0 ? ratio : 1.0;
    RECT wr{};
""", """    (void)ratio;
    const double r = dp_px(h);
    RECT wr{};
""")
rep(SRC + "app.cpp", """        const int w     = (int)std::lround(ui::Cfg::floatWidth().value * r);
        const int thick = (int)std::lround(ui::Cfg::thickness().value * r);
""", """        const double now   = dp_px(h);
        const int    w     = (int)std::lround(ui::Cfg::floatWidth().value * now);
        const int    thick = (int)std::lround(ui::Cfg::thickness().value * now);
""")

# ---- The apps menu: the room it has and its margin
rep(SRC + "apps.cpp", """#include "src/apps.h"
""", """#include "src/apps.h"
#include "src/app.h"          // dp_px
""")
rep(SRC + "apps/window.inl", """        const UINT dpi  = bar ? ::GetDpiForWindow(bar) : ::GetDpiForSystem();
        const double r  = dpi ? dpi / 96.0 : 1.0;
""", """        const double r  = app::dp_px(bar);
""")
rep(SRC + "apps/window.inl", """    const int m   = ::MulDiv(ui::Cfg::appMenuMargin().value, (int)::GetDpiForWindow(h), 96);
""", """    const int m   = (int)std::lround(ui::Cfg::appMenuMargin().value * app::dp_px(h));
""")

# ---- Places told without a ratio
rep(SRC + "tasks.cpp", """#include "src/link.h"
""", """#include "src/app.h"   // dp_px
#include "src/link.h"
""")
rep(SRC + "tasks/rows.inl", """// Pixels per dp for a place on `bar`: as the bar said it, else the bar
// window's own DPI -- as""", """// Pixels per dp for a place on `bar`: as the bar said it, else the bar
// window's own (app::dp_px) -- as""")
rep(SRC + "tasks/rows.inl", """    const UINT dpi = bar ? ::GetDpiForWindow(bar) : 0;
    return dpi ? dpi / 96.0 : 1.0;
""", """    return app::dp_px(bar);
""")
rep(SRC + "tray.cpp", """#include "src/clock.h"
""", """#include "src/app.h"   // dp_px
#include "src/clock.h"
""")
rep(SRC + "tray.cpp", "p.ratio > 0 ? p.ratio : ::GetDpiForWindow(b.h) / 96.0;", "p.ratio > 0 ? p.ratio : app::dp_px(b.h);")
rep(SRC + "tray.cpp", "p.ratio > 0 ? p.ratio : ::GetDpiForWindow(bar) / 96.0;", "p.ratio > 0 ? p.ratio : app::dp_px(bar);")

# ---- The previews, drawn by GDI: as large as the rest
T = SRC + "thumbs.cpp"
rep(T, """// The toolbar's row under the picture: its height (dp), 0 with no buttons;
""", """// A monitor's DPI with Winzee's own size in it (Cfg.uiScale, tens of
// percent): the preview is drawn here, not by DIL, and grows with the rest.
UINT sized_dpi(UINT dpi) { return (UINT)MulDiv((int)dpi, ui::Cfg::uiScale().value, 10); }

// The toolbar's row under the picture: its height (dp), 0 with no buttons;
""")
rep(T, "::GetDpiForWindow(hwnd);\n", "sized_dpi(::GetDpiForWindow(hwnd));\n", 3)
rep(T, "MulDiv(head_dp(), ::GetDpiForWindow(hwnd), 96)", "MulDiv(head_dp(), sized_dpi(::GetDpiForWindow(hwnd)), 96)")
rep(T, """        dpiX = dpiY = 96;
""", """        dpiX = dpiY = 96;
    dpiX = sized_dpi(dpiX);
""")

# ---- DIL's Windows host: a docked bar docked again at another scale
rep("dil/dil/support/dil_desktop_win32.h", """    HMONITOR ab_monitor    = nullptr;
""", """    HMONITOR ab_monitor    = nullptr;
    float    ab_scale      = 0.0f;    // px per dp when last docked: at another it docks again (prepare_window)
""")
rep("dil/dil/support/dil_desktop_win32.cpp", """    const float s = scale_on(mon);
    const int   t = (std::max)(1, (int)lroundf(ab.thickness * s));
""", """    const float s = scale_on(mon);
    const int   t = (std::max)(1, (int)lroundf(ab.thickness * s));
    nw.ab_scale   = window_scale(nw);
""")
rep("dil/dil/support/dil_desktop_win32.cpp", """            report(nw);
    }

    // Its own width and height written again by the .dil (`camera.width =
""", """            report(nw);
    }
    // A docked bar's strip is its thickness in dp: docked again at the new
    // scale, or it kept the old one's pixels (dock_k is the other hosts').
    if (w.docked() && nw.ab_applied && fabsf(s - nw.ab_scale) > 0.0005f)
        nw.pending |= kWantDock;

    // Its own width and height written again by the .dil (`camera.width =
""")


def main():
    texts, bad = {}, 0
    for path, old, new, count in EDITS:
        if path not in texts:
            with open(path, encoding="utf-8", newline="") as f:
                raw = f.read()
            texts[path] = (raw.replace("\r\n", "\n"), "\r\n" in raw)
            if "\r\n" in raw and raw.count("\n") != raw.count("\r\n"):
                print("MIXED line ends:", path)
                bad += 1
        text, crlf = texts[path]
        if text.count(old) != count:
            print("%d matches, %d wanted: %s: %r" % (text.count(old), count, path, old[:70]))
            bad += 1
            continue
        texts[path] = (text.replace(old, new), crlf)
    if bad:
        sys.exit("nothing written")
    for path, (text, crlf) in texts.items():
        with open(path, "w", encoding="utf-8", newline="") as f:
            f.write(text.replace("\n", "\r\n") if crlf else text)
    print("%d edits in %d files" % (len(EDITS), len(texts)))


main()
