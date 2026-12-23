#
# winzee_shell -- winzee's UI process: the bars (one Window per monitor), the
# apps menu, popup menus and the settings window, drawn by DIL. winzee.dll in
# Explorer starts it and feeds it what only Explorer knows.
#
#     ..\build-all.bat -Part shell -Run
#     (= <DIL checkout>\build.bat <this folder> -Platform windows -LocalDil)
#
cmake_minimum_required(VERSION 3.22)

# Which DIL: find-dil.cmake (a copy of DIL's, at winzee's root) finds the checkout -- -DDIL_ROOT,
# DIL_ROOT, the dil-root.txt at winzee's root (../dil), else a DIL checkout above or a dil/
# beside -- and includes its dil-use.cmake, which reads Manifest.json's "dil" ("local": that
# checkout's working tree). Before project(): it picks the toolchain file too. Sets DIL_DIR.
include(${CMAKE_CURRENT_SOURCE_DIR}/../find-dil.cmake)
project(winzee_shell LANGUAGES CXX C)

# The output folder's name (build.ps1 reads this line): not "shell-win64".
set(DIL_APP_NAME winzee_shell)

include(${DIL_DIR}/CMakeLists.txt)

if(NOT WIN32 OR ANDROID)
    message(FATAL_ERROR "winzee_shell is a Windows app: build it with build-all.bat")
endif()

dil_app(
    SOURCES
        main.cpp
        src/api.cpp
        src/api_apps.cpp
        src/api_clock.cpp
        src/api_host.cpp
        src/api_jumps.cpp
        src/api_pins.cpp
        src/api_settings.cpp
        src/api_tasks.cpp
        src/api_tray.cpp
        src/app.cpp
        src/apps.cpp
        src/backup.cpp
        src/bar_window.cpp
        src/engine/app_scanner.cpp
        src/engine/fuzzy.cpp
        src/engine/jump_list.cpp
        src/engine/shell_menu.cpp
        src/jumps.cpp
        src/link.cpp
        src/log_file.cpp
        src/clock.cpp
        src/win_keys.cpp
        src/work.cpp
        src/end_task_setting.cpp
        src/network.cpp
        src/engine/win_icons.cpp
        src/engine/window_places.cpp
        src/engine/window_tracker.cpp
        src/pins.cpp
        src/settings.cpp
        src/settings_ui.cpp
        src/store.cpp
        src/sysicons.cpp
        src/toasts.cpp
        src/tasks.cpp
        src/thumbs.cpp
        src/tray.cpp
        src/winzoo_import.cpp
    # winzee.db: every statement, checked against the schema when dilc builds.
    QUERIES   ${CMAKE_CURRENT_SOURCE_DIR}/src/winzee.qry
    # Segoe Fluent Icons smoothed both ways under DirectWrite, as Filo does.
    GLYPH_SMOOTHING UNHINTED
    # The C library from Windows' ucrtbase.dll, not a copy in the exe.
    HYBRID_CRT
    STYLE     fluent
    DIL       ${CMAKE_CURRENT_SOURCE_DIR}/ui/shell.dil
              ${CMAKE_CURRENT_SOURCE_DIR}/ui/bar.dil
              ${CMAKE_CURRENT_SOURCE_DIR}/ui/taskbutton.dil
              ${CMAKE_CURRENT_SOURCE_DIR}/ui/taskghost.dil
              ${CMAKE_CURRENT_SOURCE_DIR}/ui/stackitem.dil
              ${CMAKE_CURRENT_SOURCE_DIR}/ui/progressfill.dil
              ${CMAKE_CURRENT_SOURCE_DIR}/ui/windowmenu.dil
              ${CMAKE_CURRENT_SOURCE_DIR}/ui/barmenu.dil
              ${CMAKE_CURRENT_SOURCE_DIR}/ui/jumpitems.dil
              ${CMAKE_CURRENT_SOURCE_DIR}/ui/powermenu.dil
              ${CMAKE_CURRENT_SOURCE_DIR}/ui/calendarmenu.dil
              ${CMAKE_CURRENT_SOURCE_DIR}/ui/barmainmenu.dil
              ${CMAKE_CURRENT_SOURCE_DIR}/ui/pinmenu.dil
              ${CMAKE_CURRENT_SOURCE_DIR}/ui/traybutton.dil
              ${CMAKE_CURRENT_SOURCE_DIR}/ui/appsmenu.dil
              ${CMAKE_CURRENT_SOURCE_DIR}/ui/settings.dil
              ${CMAKE_CURRENT_SOURCE_DIR}/ui/nameask.dil
              ${CMAKE_CURRENT_SOURCE_DIR}/ui/pinoptions.dil
              ${CMAKE_CURRENT_SOURCE_DIR}/ui/groupoptions.dil
              ${CMAKE_CURRENT_SOURCE_DIR}/ui/groupapp.dil
              ${CMAKE_CURRENT_SOURCE_DIR}/ui/searchclear.dil
              ${CMAKE_CURRENT_SOURCE_DIR}/ui/globals.dil
              ${CMAKE_CURRENT_SOURCE_DIR}/ui/api_host.dil
              ${CMAKE_CURRENT_SOURCE_DIR}/ui/api_tasks.dil
              ${CMAKE_CURRENT_SOURCE_DIR}/ui/api_pins.dil
              ${CMAKE_CURRENT_SOURCE_DIR}/ui/api_clock.dil
              ${CMAKE_CURRENT_SOURCE_DIR}/ui/api_jumps.dil
              ${CMAKE_CURRENT_SOURCE_DIR}/ui/api_apps.dil
              ${CMAKE_CURRENT_SOURCE_DIR}/ui/api_settings.dil
              ${CMAKE_CURRENT_SOURCE_DIR}/ui/api_tray.dil
    NAMESPACE ui
    # ../include: winzee/ipc.h, shared with winzee.dll.
    INCLUDES  ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/../include)
