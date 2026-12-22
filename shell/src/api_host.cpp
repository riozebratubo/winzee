// Host's controller: what ui/api_host.dil's functions do (`global Host
// controller`; the interface, ui::HostController, is dilc's). Made from the
// native bodies the .dil had (tools/make_controllers.py).
#include "src/api.h"

#include "api_host.dil.h"

#include "src/app.h"
#include "dil/support/dil_desktop_win32.h"
#include "dil/runtime/dil_log.h"

namespace wz {
namespace api {

namespace {

class HostApi final : public ui::HostController
{
public:
    void openSettings() override { wz::app::open_settings(); }
    void quit() override { wz::app::quit(); }
    void restart() override { wz::app::restart(); }
    void barsUp(int bars) override { wz::app::bars_up(bars); }
    void rebuildIcons() override { wz::app::rebuild_icons(); }
    void placeFloatingBar(const std::string& screen, double ratio) override { wz::app::place_floating_bar(screen, ratio); }
    void moveFloatingBar(const std::string& screen, double dx, double dy, double ratio, bool save) override { wz::app::move_floating_bar(screen, dx, dy, ratio, save); }
    void darkTitles(bool dark) override { dil::desktop::win32::set_window_titles_dark(dark); }
    void logLine(const std::string& text) override { dil::log_info("winzee", "[ui] %s", text.c_str()); }
};

HostApi g_api;

} // namespace

void connect_host() { ui::Host::set_controller(&g_api); }

} // namespace api
} // namespace wz
