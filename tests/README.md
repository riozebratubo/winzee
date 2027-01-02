# Winzee's tests

A CMake project of its own, built with DIL's test framework (`dil/test`; the
guide is DIL's `docs/TESTING.md`). Nothing here is part of what Setup
installs.

## Running them

From Winzee's folder (the DIL checkout is found as the app's is: `-DDIL_ROOT`,
`DIL_ROOT`, or `dil-root.txt`):

```powershell
cmake -S tests -B build\tests -A x64
cmake --build build\tests --config Release
ctest --test-dir build\tests -C Release -L dil --output-on-failure
```

From the DIL checkout, with its own runner:

```powershell
.\tests\dil-test.ps1 -Suites <winzee>\tests
```

Each test is an executable and a complete runner: `build\tests\Release\fuzzy_test.exe Match/*`
runs one suite, `-functions` lists the tests, `-shuffle -repeat 3` finds tests that
lean on each other.

## What is covered

| test | what it checks | code under test |
| --- | --- | --- |
| `clock_format_test` | the clock's time and date patterns: every token, 12-hour edge cases, the region's names | `shell/src/clock_format.h` |
| `backup_json_test` | the backup file's reader (escapes, surrogates, broken and nested input), its writer, numbers and colours read safely, paths written to travel, a pin's parameters there and back | `shell/src/backup_json.h` |
| `backup_summary_test` | what an import says before it is done: pins on a network share, scripts and command interpreters, pins under a name of the file's own | `shell/src/backup_summary.h` |
| `saved_order_test` | a saved order of buttons or icons brought up to what is shown after a drag | `shell/src/saved_order.h` |
| `store_test` | winzee.db's lists on a database of the test's own (`:memory:`): read back as written, a list with a row refused left as it was and counted, the pins' options, paths compared without case | `shell/src/store.cpp`, `shell/src/winzee.qry` |
| `ui_scale_test` | the Size setting's value: kept to a step of 5 within its range, the tens of percent it was once stored in read as percent, a value read back unchanged | `shell/src/ui_scale.h` |
| `ipc_test` | the link's records: one shorter or longer than its reader knows, a `WM_COPYDATA` that is not ours, handles and coordinates at their edges | `include/winzee/ipc.h` |
| `fuzzy_test` | the apps menu's search: folding without case or accents, the kinds of match and their order | `shell/src/engine/fuzzy.cpp` |
| `search_golden_test` | every score of the search over a made corpus of 160,000 names and queries, as one number: a change of any score moves it (the scoring is DIL's `dil/search`, shared with other apps) | `shell/src/engine/fuzzy.cpp`, DIL's `dil/search/dil_search.h` |

These are the parts of the shell that need neither Windows' desktop nor DIL's
runtime around them: plain functions over strings and lists.

## Adding a test

1. Put the logic where a test can reach it: a header (or a `.cpp`) that
   includes nothing of DIL's runtime and reads no global of the shell's.
   `clock_format.h` was cut out of `clock.cpp` this way -- `clock.cpp` reads the
   time and the region's names from Windows, the header turns them into text.
2. Add `<name>_test.cpp` here with `DIL_TEST(Suite, name) { ... }` and the
   checks (`COMPARE`, `VERIFY`), and a `dil_add_test(...)` in `CMakeLists.txt`.

## What to cover next

In the order that would catch the most:

- **The task buttons' order and stacks** (`shell/src/tasks.cpp`): the rules for
  where a new window goes, stacks kept together, windows away and back. They
  are the densest logic in the shell and live among some twenty-five
  file-scope containers; moved behind one small type that takes the windows
  as plain values, they can be tested without a desktop.
- **The pins' tokens** (`shell/src/pins.cpp`): a group's token taken apart and
  put back together (`parse_group`, `build_group`), a pin found again after
  the list changed (`locate`).
- **The settings** (`shell/src/settings.cpp`): values parsed, clamped and kept
  in order (`minButtonWidth` / `maxButtonWidth`) -- with DIL's test host and
  the real `globals.dil` (`dil_add_test(... DIL ...)`). (The Size setting's
  own rule is covered: `ui_scale_test`.)
- **The database's failed reads** (`shell/src/store.cpp`): a list that could
  not be read is never written over (`store_test` covers the writes).
- **A backup's import, all or nothing** (`shell/src/backup.cpp`,
  `settings::Batch::abandon`): with DIL's test host, as the settings.
- **The screens**, driven headless (`dil::test::Screen`): the settings window's
  search, the apps menu's keyboard.
