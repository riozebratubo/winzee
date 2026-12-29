// What an import says before it is done (shell/src/backup_summary.h): the
// pins of a backup that deserve a look -- on a network share, a script or a
// command interpreter, shown under a name of the file's own -- found by
// reading the file alone.

#include "dil/test/dil_test.h"

#include "src/backup_summary.h"

#include <string>
#include <vector>

using wz::backup::ImportSummary;
using wz::backup::is_network_path;
using wz::backup::Json;
using wz::backup::pin_targets;
using wz::backup::runs_commands;
using wz::backup::summarize;

namespace {

const std::string kSep(1, '\x01');

// A pinned group's token, as pins.cpp builds it.
std::string group(const std::string& name, const std::vector<std::string>& apps, const std::string& extra = "")
{
    std::string t = kSep + "F" + name + extra;
    for (const auto& a : apps)
        t += kSep + a;
    return t;
}

ImportSummary summary_of(const std::string& text)
{
    Json root;
    wz::backup::read_json(text, root);
    return summarize(root);
}

std::string quoted(const std::string& s)
{
    std::string j;
    wz::backup::quote(j, s);
    return j;
}

} // namespace

// ---- what a pin starts

DIL_TEST(PinTargets, an_app_is_its_own_path)
{
    COMPARE(pin_targets("C:\\a\\b.exe"), (std::vector<std::string>{ "C:\\a\\b.exe" }));
    COMPARE(pin_targets("shell:AppsFolder\\Some.App_x!App"), (std::vector<std::string>{ "shell:AppsFolder\\Some.App_x!App" }));
    COMPARE(pin_targets("").size(), (size_t)0);
}

DIL_TEST(PinTargets, a_group_is_its_apps)
{
    COMPARE(pin_targets(group("Tools", { "C:\\a.exe", "D:\\b.lnk" })), (std::vector<std::string>{ "C:\\a.exe", "D:\\b.lnk" }));
    // Its options and its cover are no apps of it.
    const std::string extra = std::string(1, '\x03') + "ic4" + std::string(1, '\x02') + "C:\\cover.exe";
    COMPARE(pin_targets(group("Tools", { "C:\\a.exe" }, extra)), (std::vector<std::string>{ "C:\\a.exe" }));
    COMPARE(pin_targets(group("Empty", {})).size(), (size_t)0);
    VERIFY(wz::backup::is_group_pin(group("Empty", {})));
    VERIFY(!wz::backup::is_group_pin("C:\\a.exe"));
}

// ---- on another computer

DIL_TEST(NetworkPath, a_share_is_one)
{
    VERIFY(is_network_path("\\\\server\\share\\app.exe"));
    VERIFY(is_network_path("//server/share/app.exe"));
    VERIFY(is_network_path("\\\\?\\UNC\\server\\share\\app.exe"));
    VERIFY(is_network_path("\\\\10.0.0.5\\c$\\x.bat"));
}

DIL_TEST(NetworkPath, this_computers_own_paths_are_not)
{
    VERIFY(!is_network_path("C:\\Windows\\notepad.exe"));
    VERIFY(!is_network_path("\\\\?\\C:\\a very long path\\a.exe"));
    VERIFY(!is_network_path("\\\\.\\pipe\\x"));
    VERIFY(!is_network_path("%USERPROFILE%\\a.lnk"));
    VERIFY(!is_network_path("shell:AppsFolder\\X!App"));
    VERIFY(!is_network_path(""));
    VERIFY(!is_network_path("\\\\"));
}

// ---- a script, or a program that runs commands

DIL_TEST(RunsCommands, scripts_by_their_extension)
{
    VERIFY(runs_commands("C:\\x\\setup.bat"));
    VERIFY(runs_commands("C:\\x\\RUN.CMD"));
    VERIFY(runs_commands("D:\\tools\\do.ps1"));
    VERIFY(runs_commands("D:\\tools\\a.vbs"));
    VERIFY(runs_commands("D:\\tools\\a.hta"));
    VERIFY(runs_commands("D:\\tools\\a.scr"));
}

DIL_TEST(RunsCommands, interpreters_by_their_name)
{
    VERIFY(runs_commands("C:\\Windows\\System32\\cmd.exe"));
    VERIFY(runs_commands("C:\\Windows\\System32\\WindowsPowerShell\\v1.0\\PowerShell.exe"));
    VERIFY(runs_commands("mshta.exe"));
    VERIFY(runs_commands("C:/Windows/System32/rundll32.exe"));
}

DIL_TEST(RunsCommands, an_ordinary_app_does_not)
{
    VERIFY(!runs_commands("C:\\Windows\\notepad.exe"));
    VERIFY(!runs_commands("C:\\Users\\ann\\Desktop\\Chrome.lnk"));
    VERIFY(!runs_commands("shell:AppsFolder\\Microsoft.WindowsCalculator_8wekyb3d8bbwe!App"));
    // A folder whose name ends like a script's is no script: the file's own name counts.
    VERIFY(!runs_commands("C:\\my.bat\\app.exe"));
    VERIFY(!runs_commands("C:\\notcmd.exe"));
    VERIFY(!runs_commands(""));
}

// ---- the whole file

DIL_TEST(ImportSummary, counts_what_the_file_holds)
{
    const std::string text = std::string(R"({ "winzee": 2,
        "settings": { "showClock": true, "thickness": 44, "theme": 3 },
        "pins": {
          "bar":  { "": ["C:\\a.exe", )") + quoted(group("G", { "C:\\b.exe", "C:\\c.exe" })) + R"(],
                    "MON1": ["C:\\d.exe"] },
          "menu": { "": ["C:\\e.exe", "C:\\f.exe"] } } })";
    const ImportSummary s = summary_of(text);
    COMPARE(s.settings, 3);
    COMPARE(s.bar_apps, 4);    // a, the group's b and c, and d on the other monitor
    COMPARE(s.groups, 1);
    COMPARE(s.menu_apps, 2);
    VERIFY(!s.has_warnings());
    COMPARE(s.end_task, -1);
    COMPARE(s.explorer.size(), (size_t)0);
}

DIL_TEST(ImportSummary, flags_network_and_command_pins_once_each)
{
    const std::string share = "\\\\evil\\share\\tool.exe";
    const std::string text  = std::string(R"({ "winzee": 2, "pins": {
          "bar":  { "": [)") + quoted(share) + ", " + quoted(group("G", { share, "C:\\Windows\\System32\\cmd.exe" })) +
                             R"(] },
          "menu": { "": [)" + quoted("\\\\evil\\share\\run.bat") + R"(] } } })";
    const ImportSummary s = summary_of(text);
    VERIFY(s.has_warnings());
    // The share's program is pinned twice (on the bar and in the group): said once.
    COMPARE(s.network, (std::vector<std::string>{ share, "\\\\evil\\share\\run.bat" }));
    COMPARE(s.commands, (std::vector<std::string>{ "C:\\Windows\\System32\\cmd.exe", "\\\\evil\\share\\run.bat" }));
    COMPARE(s.bar_apps, 3);
    COMPARE(s.menu_apps, 1);
}

DIL_TEST(ImportSummary, names_of_the_files_own)
{
    const ImportSummary s = summary_of(R"({ "winzee": 2,
        "pinName": { "C:\\x\\updater.exe": "Google Chrome", "C:\\y.exe": "", "C:\\z.exe": 5 } })");
    COMPARE(s.named.size(), (size_t)1);   // an empty name, or one that is no text, names nothing
    COMPARE(s.named[0].first, std::string("Google Chrome"));
    COMPARE(s.named[0].second, std::string("C:\\x\\updater.exe"));
    VERIFY(s.has_warnings());
}

DIL_TEST(ImportSummary, parameters_of_the_files_own)
{
    const ImportSummary s = summary_of(R"({ "winzee": 2,
        "pinParams": { "C:\\x\\app.exe": "--run \"a b\"", "C:\\y.exe": "", "C:\\z.exe": 5 } })");
    COMPARE(s.params.size(), (size_t)1);
    COMPARE(s.params[0].first, std::string("C:\\x\\app.exe"));
    COMPARE(s.params[0].second, std::string("--run \"a b\""));
    VERIFY(s.has_warnings());
}

DIL_TEST(ImportSummary, the_system_options_it_sets)
{
    const ImportSummary s = summary_of(R"({ "winzee": 2,
        "windows": { "taskbarEndTask": true },
        "explorer": { "HideTaskbar": 0, "Trace": 1, "Odd": "text" } })");
    COMPARE(s.end_task, 1);
    COMPARE(s.explorer, (std::vector<std::string>{ "HideTaskbar", "Trace" }));
    VERIFY(!s.has_warnings());   // said in the summary, but nothing to look at pin by pin
}

DIL_TEST(ImportSummary, a_file_of_another_shape_is_read_without_harm)
{
    // What is not where it should be is passed over, as the import passes it over.
    const ImportSummary s = summary_of(R"({ "winzee": 2, "settings": [1, 2], "pins": { "bar": ["x"], "menu": 3 },
        "pinName": ["a"], "explorer": 1, "windows": { "taskbarEndTask": "yes" } })");
    COMPARE(s.settings, 0);
    COMPARE(s.bar_apps, 0);
    COMPARE(s.menu_apps, 0);
    COMPARE(s.named.size(), (size_t)0);
    COMPARE(s.explorer.size(), (size_t)0);
    COMPARE(s.end_task, -1);
}
