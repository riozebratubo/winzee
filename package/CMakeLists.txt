#
# winzee -- all of Winzee in one build: the package Setup installs from.
#
# A DIL bundle (DIL's dil/cmake/dil_bundle.cmake), so DIL's build scripts and
# its BuildAll app build it as the app "winzee" (DIL's external-apps.txt lists
# this folder):
#
#     ..\build-all.bat                         (winzee's own: this, into out\)
#     <DIL>\build.bat winzee -Platform windows -LocalDil [-Debug]
#
# It builds, each in a sub-build of its own under build\win64-winzee[-debug]\:
#
#   core    the Explorer side, winzee's root CMakeLists.txt, with MSVC (cl.exe)
#           and the static CRT as build.bat builds it, without the probe tools:
#           winzee_loader.dll, winzee.dll, winzee_xaml.dll, winzee_install.exe
#   shell   the DIL shell app (..\shell): winzee_shell.exe
#   setup   the DIL installer (..\setup): winzee_setup.exe
#
# and puts them together in out\winzee-win64[-debug]\ (a debug build with their
# PDBs): run winzee_setup.exe from there, or copy the folder to another PC.
#
# Winzee's version is the shell's (shell\Manifest.json), as Setup's is; this
# folder's Manifest.json says it too (DIL's build-all and BuildAll show it),
# and the configure stops when the two differ.
#
cmake_minimum_required(VERSION 3.22)

get_filename_component(WINZEE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)

# Which DIL: find-dil.cmake (a copy of DIL's, at winzee's root) finds the checkout -- -DDIL_ROOT,
# DIL_ROOT, the dil-root.txt at winzee's root (../dil), else a DIL checkout above or a dil/
# beside -- and includes its dil-use.cmake, which reads Manifest.json's "dil" ("local": that
# checkout's working tree). Before project(): it picks the toolchain file too. Sets DIL_DIR.
include(${WINZEE_ROOT}/find-dil.cmake)
project(winzee_package LANGUAGES NONE)

# The output folder's name (build-windows.ps1 reads this line): out\winzee-win64.
set(DIL_APP_NAME winzee)

include(${DIL_DIR}/cmake/dil_bundle.cmake)

# --- the version: the shell's, and this Manifest.json's the same -------------
function(_winzee_version out manifest)
    file(READ "${manifest}" _json)
    string(JSON _v ERROR_VARIABLE _err GET "${_json}" version)
    if(_err)
        message(FATAL_ERROR "${manifest} has no \"version\"")
    endif()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${manifest}")
    set(${out} "${_v}" PARENT_SCOPE)
endfunction()
_winzee_version(WINZEE_VERSION  "${WINZEE_ROOT}/shell/Manifest.json")
_winzee_version(_package_version "${CMAKE_CURRENT_SOURCE_DIR}/Manifest.json")
if(NOT _package_version STREQUAL WINZEE_VERSION)
    message(FATAL_ERROR "package\\Manifest.json says version ${_package_version}, shell\\Manifest.json "
                        "${WINZEE_VERSION}: Winzee's version is the shell's, so set the same in both")
endif()
message(STATUS "Winzee ${WINZEE_VERSION}")

if(DIL_DEBUG)
    set(_core_config Debug)
else()
    set(_core_config Release)
endif()

# --- core: the Explorer side, with MSVC ---------------------------------------
# cl.exe is on the PATH: DIL's build-windows.ps1 runs the whole build inside
# vcvars64. Not DIL's toolchain: these DLLs load into Explorer, and are built
# as winzee's own build.bat builds them.
set(_core_bin "${CMAKE_BINARY_DIR}/core/bin")
set(_core_files winzee_loader.dll winzee.dll winzee_xaml.dll winzee_install.exe)
set(_core_byproducts "")
foreach(_f IN LISTS _core_files)
    list(APPEND _core_byproducts "${_core_bin}/${_f}")
endforeach()
ExternalProject_Add(core
    SOURCE_DIR       "${WINZEE_ROOT}"
    BINARY_DIR       "${CMAKE_BINARY_DIR}/core"
    CMAKE_GENERATOR  "${CMAKE_GENERATOR}"
    CMAKE_ARGS       "-DCMAKE_MAKE_PROGRAM=${CMAKE_MAKE_PROGRAM}"
                     "-DCMAKE_C_COMPILER=cl.exe"
                     "-DCMAKE_CXX_COMPILER=cl.exe"
                     "-DCMAKE_BUILD_TYPE=${_core_config}"
                     "-DWINZEE_BUILD_TOOLS=OFF"
    BUILD_ALWAYS     TRUE
    INSTALL_COMMAND  ""
    BUILD_BYPRODUCTS ${_core_byproducts}
    USES_TERMINAL_BUILD TRUE)

# --- the DIL apps, one after the other ----------------------------------------
dil_bundle_app(shell SOURCE_DIR "${WINZEE_ROOT}/shell" CMAKE_ARGS "-DDIL_ROOT=${DIL_ROOT}")
dil_bundle_app(setup SOURCE_DIR "${WINZEE_ROOT}/setup" CMAKE_ARGS "-DDIL_ROOT=${DIL_ROOT}")

# --- what goes into out\winzee-win64[-debug]\ ---------------------------------
# The files Setup installs (setup\src\installer.cpp, kPayload) beside it.
set(_files
    winzee_shell.exe "${shell_EXE}")
foreach(_f IN LISTS _core_files)
    list(APPEND _files "${_f}" "${_core_bin}/${_f}")
endforeach()
if(DIL_DEBUG)
    list(APPEND _files winzee_setup.pdb "${setup_PDB}" winzee_shell.pdb "${shell_PDB}")
    foreach(_f IN LISTS _core_files)
        get_filename_component(_stem "${_f}" NAME_WE)
        list(APPEND _files "${_stem}.pdb" "${_core_bin}/${_stem}.pdb")
    endforeach()
endif()
dil_bundle(MAIN winzee_setup.exe "${setup_EXE}" FILES ${_files})
