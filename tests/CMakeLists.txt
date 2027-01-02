# Winzee's tests: a desktop CMake project of its own, never part of what
# Setup installs (DIL's docs/TESTING.md). Each dil_add_test() is one
# executable, a complete runner; ctest runs them all under the label "dil".
#
# From Winzee's folder (the DIL checkout found as the app's is: -DDIL_ROOT,
# DIL_ROOT, dil-root.txt):
#
#   cmake -S tests -B build/tests -A x64
#   cmake --build build/tests --config Release
#   ctest --test-dir build/tests -C Release -L dil --output-on-failure
#
# or, from the DIL checkout:  .\tests\dil-test.ps1 -Suites <winzee>\tests
#
# What is tested so far is the shell's logic that needs nothing of Windows'
# desktop or DIL's runtime around it -- headers written (or moved out) for
# that: the clock's patterns, the backup file's reader and writer, what an
# import says before it is done, the saved order of buttons and icons, the
# apps menu's name matching and the Size setting's value. See tests/README.md
# for what to add next.
cmake_minimum_required(VERSION 3.22)

# Only the checkout: a test suite includes DIL's dil/CMakeLists.txt itself
# and always builds against that working tree (find-dil.cmake).
set(FIND_DIL_NO_USE ON)
include(${CMAKE_CURRENT_SOURCE_DIR}/../find-dil.cmake)
project(winzee_tests LANGUAGES CXX C)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# dilc and dil_add_test(), as any app has them.
include("${DIL_ROOT}/dil/CMakeLists.txt")

get_filename_component(SHELL "${CMAKE_CURRENT_LIST_DIR}/../shell" ABSOLUTE)

# The clock's time and date patterns (shell/src/clock_format.h).
dil_add_test(clock_format_test
    SOURCES  clock_format_test.cpp
    INCLUDES "${SHELL}")

# The backup file: its JSON reader and writer, numbers and colours read
# safely, paths written to travel (shell/src/backup_json.h).
dil_add_test(backup_json_test
    SOURCES  backup_json_test.cpp "${DIL_ROOT}/json/dil_json.cpp"
    INCLUDES "${SHELL}")

# What an import says before it is done (shell/src/backup_summary.h).
dil_add_test(backup_summary_test
    SOURCES  backup_summary_test.cpp "${DIL_ROOT}/json/dil_json.cpp"
    INCLUDES "${SHELL}")

# A saved order brought up to what is shown (shell/src/saved_order.h).
dil_add_test(saved_order_test
    SOURCES  saved_order_test.cpp
    INCLUDES "${SHELL}")

# The apps menu's search: folding and scoring (shell/src/engine/fuzzy.cpp).
dil_add_test(fuzzy_test
    SOURCES  fuzzy_test.cpp "${SHELL}/src/engine/fuzzy.cpp"
    INCLUDES "${SHELL}")

# The search's every score over a made corpus, held to what it was.
dil_add_test(search_golden_test
    SOURCES  search_golden_test.cpp "${SHELL}/src/engine/fuzzy.cpp"
    INCLUDES "${SHELL}")

# winzee.db's lists on a database of the test's own (shell/src/store.cpp,
# shell/src/winzee.qry): read back as written, written whole or not at all.
dil_add_test(store_test
    SOURCES  store_test.cpp "${SHELL}/src/store.cpp"
    INCLUDES "${SHELL}")
dil_add_queries(store_test "${SHELL}/src/winzee.qry")

# The Size setting's value: percent by 5, its old tens (shell/src/ui_scale.h).
dil_add_test(ui_scale_test
    SOURCES  ui_scale_test.cpp
    INCLUDES "${SHELL}")

# The link's records as either side reads them (include/winzee/ipc.h).
dil_add_test(ipc_test
    SOURCES  ipc_test.cpp
    INCLUDES "${SHELL}/../include")
