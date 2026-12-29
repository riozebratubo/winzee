// Pins's controller: what ui/api_pins.dil's functions do (`global Pins
// controller`; the interface, ui::PinsController, is dilc's). Made from the
// native bodies the .dil had.
#include "src/api.h"

#include "api_pins.dil.h"

#include "src/pins.h"

namespace wz {
namespace api {

namespace {

class PinsApi final : public ui::PinsController
{
public:
    void launch(const std::string& path, const std::string& screen) override { wz::pins::launch(path, screen); }
    void launchPin(const std::string& path, const std::string& screen) override { wz::pins::launch_pin(path, screen); }
    bool openWith(const std::string& path, const std::string& files, const std::string& screen) override { return wz::pins::open_with(path, files, screen); }
    void pinWindow(const std::string& screen, const std::string& key) override { wz::pins::pin_window(screen, key); }
    void unpin(const ui::PinRef& pin) override { wz::pins::unpin(pin.screen, pin.at, pin.token); }
    void unpinWindow(const std::string& screen, const std::string& key) override { wz::pins::unpin_window(screen, key); }
    void move(const ui::PinRef& from, const ui::PinRef& to) override { wz::pins::move(from.screen, from.at, from.token, to.at, to.token); }
    bool pinPathAt(const std::string& screen, const std::string& path, int at) override { return wz::pins::pin_path_at(screen, path, at); }
    void askPinProgram(const std::string& screen) override { wz::pins::ask_pin_program(screen); }
    bool isPinned(const std::string& screen, const std::string& key) const override { return wz::pins::is_pinned(screen, key); }
    bool canPinWindow(const std::string& key) const override { return wz::pins::can_pin_window(key); }
    bool isRecycleBin(const std::string& path) const override { return wz::pins::is_recycle_bin(path); }
    bool recycleBinPinned(const std::string& screen) const override { return wz::pins::recycle_bin_pinned(screen); }
    void pinRecycleBin(const std::string& screen) override { wz::pins::pin_recycle_bin(screen); }
    bool recycleBinFull() const override { return wz::pins::recycle_bin_full(); }
    void emptyRecycleBin() override { wz::pins::empty_recycle_bin(); }
    void newGroup(const std::string& screen) override { wz::pins::ask_new_group(screen); }
    void renameGroup(const ui::PinRef& group) override { wz::pins::ask_rename_group(group.screen, group.at, group.token); }
    std::vector<std::string> groupNames(const std::string& screen) const override { return wz::pins::group_names(screen); }
    void moveIntoGroup(const ui::PinRef& app, int ordinal, const std::string& name) override { wz::pins::move_into_group(app.screen, app.at, app.token, ordinal, name); }
    void ungroup(const ui::PinRef& group) override { wz::pins::ungroup(group.screen, group.at, group.token); }
    void dropIntoGroup(const ui::PinRef& app, const ui::PinRef& group) override { wz::pins::drop_into_group(app.screen, app.at, app.token, group.at, group.token); }
    void dropIntoGroupFiles(const ui::PinRef& group, const std::string& files) override { wz::pins::add_files_to_group(group.screen, group.at, group.token, files); }
    void moveInGroup(const ui::PinRef& group, const ui::ChildRef& app, int to) override { wz::pins::move_in_group(group.screen, group.at, group.token, app.at, app.path, to); }
    void takeOutOfGroup(const ui::PinRef& group, const ui::ChildRef& app) override { wz::pins::take_out_of_group(group.screen, group.at, group.token, app.at, app.path); }
    void removeFromGroup(const ui::PinRef& group, const ui::ChildRef& app) override { wz::pins::remove_from_group(group.screen, group.at, group.token, app.at, app.path); }
    void setGroupCover(const ui::PinRef& group, const ui::ChildRef& app) override { wz::pins::set_group_cover(group.screen, group.at, group.token, app.at, app.path); }
    void askGroupIcon(const ui::PinRef& group) override { wz::pins::ask_group_icon(group.screen, group.at, group.token); }
    void resetGroupIcon(const ui::PinRef& group) override { wz::pins::reset_group_icon(group.screen, group.at, group.token); }
    void nameAnswered(int ticket, const std::string& text) override { wz::pins::name_answered(ticket, text); }
    void askOptions(const std::string& path) override { wz::pins::ask_options(path); }
    void browseOpenIn(int ticket, const std::string& start) override { wz::pins::browse_open_in(ticket, start); }
    void optionsAnswered(int ticket, bool ok, const std::string& name, const std::string& params, const std::string& dir, int place) override { wz::pins::options_answered(ticket, ok, name, params, dir, place); }
    void groupOptions(const ui::PinRef& group) override { wz::pins::ask_group_options(group.screen, group.at, group.token); }
    void groupOptionsAnswered(int ticket, bool ok, bool iconsOnly, int columns) override { wz::pins::group_options_answered(ticket, ok, iconsOnly, columns); }
};

PinsApi g_api;

} // namespace

void connect_pins() { ui::Pins::set_controller(&g_api); }

} // namespace api
} // namespace wz
