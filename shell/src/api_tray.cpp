// Tray's controller: what ui/api_tray.dil's functions do (`global Tray
// controller`; the interface, ui::TrayController, is dilc's). Made from the
// native bodies the .dil had.
#include "src/api.h"

#include "api_tray.dil.h"

#include "src/network.h"
#include "src/tray.h"

#include <windows.h>   // GetDoubleClickTime

namespace wz {
namespace api {

namespace {

class TrayApi final : public ui::TrayController
{
public:
    void click(const std::string& key, ui::ClickButton button, bool doubled) override { wz::tray::click(key, (int)button, doubled); }
    void hover(const std::string& key, bool on) override { wz::tray::hover(key, on); }
    void pointerMove(const std::string& key) override { wz::tray::hover_move(key); }
    void wheel(const std::string& key, int notches) override { wz::tray::wheel(key, notches); }
    int doubleClickTime() const override { return (int)::GetDoubleClickTime(); }
    void placed(const std::string& key, const std::string& screen, double x, double y, double w, double h, double ratio) override { wz::tray::placed(key, screen, x, y, w, h, ratio); }
    void move(const std::string& key, int to) override { wz::tray::move(key, to); }
    void hide(const std::string& key) override { wz::tray::hide(key); }
    void show(const std::string& key, int to) override { wz::tray::show(key, to); }
    void setPlace(const std::string& key, int place) override { wz::tray::set_place(key, place); }
    void openNetwork(ui::NetworkPage what) override { wz::network::open((int)what); }
    void keySelect(const std::string& key) override { wz::tray::key_select(key); }
    void keyMenu(const std::string& key) override { wz::tray::key_menu(key); }
    void keyboardDone(bool back) override { wz::tray::keyboard_done(back); }
    void chevronPlaced(const std::string& screen, double x, double y, double w, double h, double ratio) override { wz::tray::chevron_placed(screen, x, y, w, h, ratio); }
};

TrayApi g_api;

} // namespace

void connect_tray() { ui::Tray::set_controller(&g_api); }

} // namespace api
} // namespace wz
