// SettingsUi's controller: what ui/api_settings.dil's functions do (`global SettingsUi
// controller`; the interface, ui::SettingsUiController, is dilc's). Made from the
// native bodies the .dil had.
#include "src/api.h"

#include "api_settings.dil.h"

#include "src/backup.h"
#include "src/settings_ui.h"
#include "src/tr.h"

namespace wz {
namespace api {

namespace {

class SettingsUiApi final : public ui::SettingsUiController
{
public:
    void windowShown() override { wz::settings_ui::window_shown(); }
    std::vector<std::string> categories() const override { return wz::settings_ui::categories(); }
    std::string firstCategory() const override { return wz::settings_ui::first_category(); }
    ui::SettingsPage pageOf(const std::string& category) const override { return wz::settings_ui::page_of(category); }
    void showCategory(const std::string& name) override { wz::settings_ui::show_category(name); }
    void search(const std::string& text) override { wz::settings_ui::search(text); }
    void setBool(const std::string& key, bool v) override { wz::settings_ui::set_bool(key, v); }
    void setInt(const std::string& key, int v) override { wz::settings_ui::set_int(key, v); }
    void setText(const std::string& key, const std::string& v) override { wz::settings_ui::set_text(key, v); }
    void setColor(const std::string& key, dil::Color colour) override { wz::settings_ui::set_color(key, colour.u32()); }
    void resetAll() override { wz::settings_ui::reset_all(); }
    void reset(const std::string& key) override { wz::settings_ui::reset(key); }
    std::string tenthsText(int v) const override { return wz::settings_ui::tenths_text(v); }
    int parseTenths(const std::string& text) const override { return wz::settings_ui::parse_tenths(text); }
    void exportSettings() override { wz::backup::export_ask(); }
    void importSettings() override { wz::backup::import_ask(); }
    void importConfirmed() override { wz::backup::import_confirmed(); }
    void importCanceled() override { wz::backup::import_canceled(); }
    std::string version() const override { return wz::settings_ui::version(); }
    std::string thirdPartyNotices() const override { return wz::settings_ui::third_party_notices(); }
    std::string trText(const std::string& source) const override { return wz::tr(source.c_str()); }
};

SettingsUiApi g_api;

} // namespace

void connect_settings() { ui::SettingsUi::set_controller(&g_api); }

} // namespace api
} // namespace wz
