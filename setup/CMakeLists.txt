#
# winzee_setup -- winzee's installer: a DIL window that says whether winzee is
# installed, and installs, upgrades or removes it (src/installer.cpp). It runs
# from the folder that holds winzee's files (build-all puts them together in
# build\package[-debug]\) and copies them to Program Files.
#
#     ..\build-all.bat -Part setup
#     (= <DIL checkout>\build.bat <this folder> -Platform windows -LocalDil)
#
cmake_minimum_required(VERSION 3.22)

# Which DIL: find-dil.cmake (a copy of DIL's, at winzee's root) finds the checkout -- -DDIL_ROOT,
# DIL_ROOT, the dil-root.txt at winzee's root (../dil), else a DIL checkout above or a dil/
# beside -- and includes its dil-use.cmake, which reads Manifest.json's "dil" ("local": that
# checkout's working tree). Before project(): it picks the toolchain file too. Sets DIL_DIR.
include(${CMAKE_CURRENT_SOURCE_DIR}/../find-dil.cmake)
project(winzee_setup LANGUAGES CXX C)

# The output folder's name (build.ps1 reads this line).
set(DIL_APP_NAME winzee_setup)

include(${DIL_DIR}/CMakeLists.txt)

if(NOT WIN32 OR ANDROID)
    message(FATAL_ERROR "winzee_setup is a Windows app: build it with build-all.bat")
endif()

# Winzee's version is the shell's (shell\Manifest.json): the installer carries
# it in its own version resource, so the version it installs is the one it says.
set(_shell_manifest "${CMAKE_CURRENT_SOURCE_DIR}/../shell/Manifest.json")
file(READ "${_shell_manifest}" _shell_json)
string(JSON WINZEE_VERSION GET "${_shell_json}" version)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_shell_manifest}")

dil_app(
    SOURCES
        main.cpp
        src/installer.cpp
        src/pack.cpp
    VERSION_NAME ${WINZEE_VERSION}
    # The C library from Windows' ucrtbase.dll, not a copy in the exe.
    HYBRID_CRT
    STYLE     fluent
    DIL       ${CMAKE_CURRENT_SOURCE_DIR}/ui/setup.dil
              ${CMAKE_CURRENT_SOURCE_DIR}/ui/globals.dil
    NAMESPACE ui
    # ../include: winzee/registry.h, install_ops.h and the rest, shared with
    # winzee_install.exe.
    INCLUDES  ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/../include
    # cabinet: Windows' Compression API, to unpack the files
    # package\pack_setup.py packed into the exe (src/pack.cpp).
    LIBS      shell32 advapi32 ole32 version cabinet)
