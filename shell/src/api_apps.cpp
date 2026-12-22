// AppsMenu's controller: what ui/api_apps.dil's functions do (`global AppsMenu
// controller`; the interface, ui::AppsMenuController, is dilc's). Made from the
// native bodies the .dil had (tools/make_controllers.py).
#include "src/api.h"

#include "api_apps.dil.h"

#include "src/apps.h"

namespace wz {
namespace api {

namespace {

class AppsMenuApi final : public ui::AppsMenuController
{
public:
    void toggle(const std::string& screen) override { wz::apps::toggle(screen); }
    void close() override { wz::apps::close(); }
    void search(const std::string& text) override { wz::apps::set_query(text); }
    void activate(const std::string& key) override { wz::apps::activate(key); }
    std::string firstKey() const override { return wz::apps::first_key(); }
    void pin(const std::string& key) override { wz::apps::pin(key); }
    void unpin(const std::string& key) override { wz::apps::unpin(key); }
    bool isPinned(const std::string& key) const override { return wz::apps::is_pinned(key); }
    void pinWindow(const std::string& screen, const std::string& key) override { wz::apps::pin_window(screen, key); }
    bool windowPinned(const std::string& screen, const std::string& key) const override { return wz::apps::window_pinned(screen, key); }
    void unpinWindow(const std::string& screen, const std::string& key) override { wz::apps::unpin_window(screen, key); }
    bool canPinToBar(const std::string& key) const override { return wz::apps::can_pin_to_bar(key); }
    bool barPinned(const std::string& key) const override { return wz::apps::bar_pinned(key); }
    void pinToBar(const std::string& key) override { wz::apps::pin_to_bar(key); }
    void unpinFromBar(const std::string& key) override { wz::apps::unpin_from_bar(key); }
    bool canRunAsAdmin(const std::string& key) const override { return wz::apps::can_run_as_admin(key); }
    void runAsAdmin(const std::string& key) override { wz::apps::run_as_admin(key); }
    bool hasFileLocation(const std::string& key) const override { return wz::apps::has_file_location(key); }
    void openFileLocation(const std::string& key) override { wz::apps::open_file_location(key); }
    bool canUninstall(const std::string& key) const override { return wz::apps::can_uninstall(key); }
    void uninstall(const std::string& key) override { wz::apps::uninstall(key); }
    bool hasMoreOptions(const std::string& key) const override { return wz::apps::has_more_options(key); }
    void moreOptions(const std::string& key) override { wz::apps::more_options(key); }
    void action(ui::AppsAction what) override { wz::apps::action((int)what); }
    bool updatesPending() const override { return wz::apps::updates_pending(); }
};

AppsMenuApi g_api;

} // namespace

void connect_apps() { ui::AppsMenu::set_controller(&g_api); }

} // namespace api
} // namespace wz
