// winzee.db's lists (shell/src/store.cpp) on a database of the test's own
// (":memory:"): a list read back as written, a list written whole or not at
// all, a write that failed counted, and paths compared without case.

#include "dil/test/dil_test.h"

#include "src/store.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>

using List = std::vector<std::string>;
namespace store = wz::store;

namespace {

// A fresh database for one test, closed as the test ends.
struct Db
{
    Db() { opened = store::open_at(":memory:"); }
    ~Db() { store::close(); }
    bool opened = false;
};

// Makes every INSERT into `table` whose `column` is "boom" fail, as a full
// disk or a busy file would fail one row of a list.
bool refuse_boom(const char* table, const char* column)
{
    const std::string sql = std::string("CREATE TRIGGER refuse_") + table + " BEFORE INSERT ON " + table +
                            " WHEN NEW." + column + " = 'boom' BEGIN SELECT RAISE(ABORT, 'refused'); END";
    return store::db().exec(sql);
}

// A folder of the test's own for a database on the disk, gone as it ends.
struct Folder
{
    explicit Folder(const char* name) : at(std::filesystem::temp_directory_path() / name)
    {
        std::filesystem::remove_all(at);
        std::filesystem::create_directories(at);
    }
    ~Folder()
    {
        store::close();
        std::error_code ignored;
        std::filesystem::remove_all(at, ignored);
    }
    std::string db() const { return (at / "winzee.db").string(); }
    int files_with(const std::string& text) const
    {
        int n = 0;
        for (const auto& e : std::filesystem::directory_iterator(at))
            n += e.path().filename().string().find(text) != std::string::npos;
        return n;
    }
    std::filesystem::path at;
};

} // namespace

DIL_TEST(Store, a_damaged_file_is_set_aside_and_a_new_one_started)
{
    Folder dir("winzee_store_test_damaged");
    {
        std::ofstream out(dir.db(), std::ios::binary);
        for (int i = 0; i < 4096; ++i)
            out << "this is no database ";
    }
    VERIFY(store::open_at(dir.db()));
    VERIFY(store::open_problem() == store::OpenProblem::Replaced);
    COMPARE(dir.files_with(".damaged-"), 1);   // kept, not thrown away
    store::set_meta("k", "v");
    store::close();
    // The new one is a database like any other.
    VERIFY(store::open_at(dir.db()));
    VERIFY(store::open_problem() == store::OpenProblem::None);
    COMPARE(store::meta("k"), std::string("v"));
}

DIL_TEST(Store, a_newer_winzees_file_is_left_alone)
{
    Folder dir("winzee_store_test_newer");
    VERIFY(store::open_at(dir.db()));
    // This build's own schema is the one it says it knows: a Migration added
    // to winzee.qry without kSchemaVersion fails here.
    VERIFY(store::open_problem() == store::OpenProblem::None);
    const int64_t mine = store::db().user_version();
    VERIFY(store::db().set_user_version(mine + 1));
    store::close();

    VERIFY(!store::open_at(dir.db()));
    VERIFY(store::open_problem() == store::OpenProblem::Newer);
    VERIFY(!store::is_open());
    COMPARE(dir.files_with(".damaged-"), 0);
}

DIL_TEST(Store, a_pinned_list_reads_back_as_written)
{
    Db db;
    VERIFY(db.opened);
    store::set_pins(store::BarPins, "", { "C:\\a.lnk", "C:\\b.exe" });
    COMPARE(store::pins(store::BarPins, ""), (List{ "C:\\a.lnk", "C:\\b.exe" }));
    // Each list is its own: the menu's, and a monitor's.
    VERIFY(store::pins(store::MenuPins, "").empty());
    store::set_pins(store::BarPins, "DISPLAY2", { "C:\\c.exe" });
    COMPARE(store::pins(store::BarPins, "DISPLAY2"), (List{ "C:\\c.exe" }));
    COMPARE(store::pin_monitors(store::BarPins), (List{ "DISPLAY2" }));
    COMPARE(store::write_failures(), 0u);
}

DIL_TEST(Store, two_pins_of_the_same_text_are_both_kept)
{
    // Two new groups both called "New group", with no apps yet.
    Db db;
    VERIFY(db.opened);
    store::set_pins(store::BarPins, "", { "group", "group" });
    COMPARE(store::pins(store::BarPins, "").size(), (size_t)2);
}

DIL_TEST(Store, a_list_with_a_row_refused_stays_as_it_was)
{
    Db db;
    VERIFY(db.opened);
    store::set_pins(store::BarPins, "", { "old1", "old2" });
    VERIFY(refuse_boom("pin", "path"));

    store::set_pins(store::BarPins, "", { "new1", "boom", "new3" });
    // Not the part of it that got through ("new1"), nor an empty list.
    COMPARE(store::pins(store::BarPins, ""), (List{ "old1", "old2" }));
    COMPARE(store::write_failures(), 1u);

    // ...and a list that can be written still is.
    store::set_pins(store::BarPins, "", { "new1", "new3" });
    COMPARE(store::pins(store::BarPins, ""), (List{ "new1", "new3" }));
    COMPARE(store::write_failures(), 1u);
}

DIL_TEST(Store, the_tray_and_task_lists_read_back_in_order)
{
    Db db;
    VERIFY(db.opened);
    store::set_tray_order({ "b|2", "a|1", "c|3" });
    store::set_task_order({ "aumid:x", "c:\\y.exe" });
    store::set_tray_hidden({ "a|1" });
    store::set_tray_removed({ "c|3" });
    COMPARE(store::tray_order(), (List{ "b|2", "a|1", "c|3" }));
    COMPARE(store::task_order(), (List{ "aumid:x", "c:\\y.exe" }));
    COMPARE(store::tray_hidden(), (List{ "a|1" }));
    COMPARE(store::tray_removed(), (List{ "c|3" }));

    // Written whole: the new list takes the old one's place.
    store::set_tray_order({ "c|3" });
    COMPARE(store::tray_order(), (List{ "c|3" }));
    // A key named twice is one icon.
    store::set_tray_order({ "a|1", "a|1", "b|2" });
    COMPARE(store::tray_order(), (List{ "a|1", "b|2" }));
    COMPARE(store::write_failures(), 0u);
}

DIL_TEST(Store, facts_about_the_shell_are_kept)
{
    Db db;
    VERIFY(db.opened);
    COMPARE(store::meta("winzoo.imported"), std::string());
    store::set_meta("winzoo.imported", "1");
    COMPARE(store::meta("winzoo.imported"), std::string("1"));
    VERIFY(!store::has_user_data());   // no setting, no pin
    store::set_pins(store::MenuPins, "", { "C:\\a.exe" });
    VERIFY(store::has_user_data());
}

DIL_TEST(Store, a_pins_options_are_kept_apart_and_dropped_when_empty)
{
    Db db;
    VERIFY(db.opened);
    store::set_pin_name("C:\\a.lnk", "Mine");
    store::set_pin_open_in("C:\\a.lnk", "D:\\work");
    COMPARE(store::pin_name("C:\\a.lnk"), std::string("Mine"));
    COMPARE(store::pin_open_in("C:\\a.lnk"), std::string("D:\\work"));
    COMPARE(store::pin_place("C:\\a.lnk"), std::string());

    // One option taken off leaves the other.
    store::set_pin_name("C:\\a.lnk", "");
    COMPARE(store::pin_name("C:\\a.lnk"), std::string());
    COMPARE(store::pin_open_in("C:\\a.lnk"), std::string("D:\\work"));

    // Written whole: what the new set leaves out is gone.
    store::set_pin_open_ins({ { "C:\\b.exe", "E:\\" } });
    COMPARE(store::pin_open_in("C:\\a.lnk"), std::string());
    COMPARE(store::pin_open_in("C:\\b.exe"), std::string("E:\\"));
    COMPARE(store::write_failures(), 0u);
}

DIL_TEST(Store, a_pins_parameters_are_kept_as_typed)
{
    Db db;
    VERIFY(db.opened);
    const std::string typed = "--profile \"My work\" %TEMP%\\a.txt";
    store::set_pin_params("C:\\a.exe", typed);
    COMPARE(store::pin_params("C:\\a.exe"), typed);
    COMPARE(store::pin_params("C:\\b.exe"), std::string());

    // Another option taken off leaves them (the row stays while one is set).
    store::set_pin_open_in("C:\\a.exe", "D:\\work");
    store::set_pin_open_in("C:\\a.exe", "");
    COMPARE(store::pin_params("C:\\a.exe"), typed);

    // Written whole, as an import does.
    store::set_all_pin_params({ { "C:\\b.exe", "-x" } });
    COMPARE(store::pin_params("C:\\a.exe"), std::string());
    COMPARE(store::all_pin_params().size(), (size_t)1);
    COMPARE(store::write_failures(), 0u);
}

DIL_TEST(Store, launches_count_and_come_back_whole)
{
    Db db;
    VERIFY(db.opened);
    store::note_launch("C:\\a.exe");
    store::note_launch("C:\\a.exe");
    store::note_launch("C:\\b.exe");
    std::map<std::string, int64_t> counts;
    for (const auto& l : store::launches())
        counts[l.path] = l.count;
    COMPARE(counts["C:\\a.exe"], (int64_t)2);
    COMPARE(counts["C:\\b.exe"], (int64_t)1);
}

DIL_TEST(Store, a_score_halves_every_two_weeks)
{
    const int64_t day = 86400;
    COMPARE(store::launch_score_now(8.0, 0, 0), 8.0);
    VERIFY(store::launch_score_now(8.0, 0, 14 * day) > 3.99 && store::launch_score_now(8.0, 0, 14 * day) < 4.01);
    VERIFY(store::launch_score_now(8.0, 0, 28 * day) > 1.99 && store::launch_score_now(8.0, 0, 28 * day) < 2.01);
    // Never grown by a clock set back, never below nothing.
    COMPARE(store::launch_score_now(8.0, 100, 50), 8.0);
    COMPARE(store::launch_score_now(-1.0, 0, day), 0.0);
}

DIL_TEST(Store, paths_are_the_same_whatever_their_letters_case)
{
    VERIFY(store::same_path("C:\\Apps\\Tool.exe", "c:\\apps\\TOOL.EXE"));
    VERIFY(!store::same_path("C:\\Apps\\Tool.exe", "C:\\Apps\\Tool2.exe"));
    // Letters past ASCII too: "Área" and "área" (UTF-8).
    VERIFY(store::same_path("C:\\\xC3\x81rea\\App.lnk", "c:\\\xC3\xA1rea\\app.lnk"));
    VERIFY(!store::same_path("C:\\\xC3\x81rea\\App.lnk", "c:\\area\\app.lnk"));
    VERIFY(store::same_path("", ""));
}
