# find-dil.cmake -- which DIL checkout an app outside DIL builds against; then that checkout's
# dil-use.cmake, which reads the app's Manifest.json "dil" (BUILD.md, "Which DIL builds an app").
#
# Copy this file into the app's repository -- one copy serves every app in it -- and include it
# before project(), by its path from the app:
#
#     cmake_minimum_required(VERSION 3.22)
#     include(${CMAKE_CURRENT_SOURCE_DIR}/../find-dil.cmake)    # wherever the copy is
#     project(myapp LANGUAGES CXX C)
#     include(${DIL_DIR}/CMakeLists.txt)
#
# The checkout is the first of:
#   1. -DDIL_ROOT=<dir> on the cmake command line (or in an IDE's CMake settings);
#   2. DIL_ROOT in the environment -- what DIL's build.ps1 / build.sh set for the build they run,
#      so a build started by them always takes their checkout;
#   3. dil-root.txt, the nearest at or above the app's folder: its first line that is neither empty
#      nor a # comment names the folder, relative to the file's own folder, or full. It says where
#      DIL is on this machine: keep it out of git;
#   4. a DIL checkout at or above the app's folder, or a folder named dil beside one of those
#      folders (an app inside a DIL checkout; dil/ next to the app's repository).
# A checkout is a folder with dil-use.cmake and dil/CMakeLists.txt in it. A folder that 1-3 name and
# that is not one stops the configure, rather than falling through to the next.
#
# Sets DIL_ROOT (the checkout) and everything dil-use.cmake sets (DIL_DIR, DIL_USE_VERSION, ...).
# With FIND_DIL_NO_USE set, it only finds the checkout: for a project that includes DIL's
# dil/CMakeLists.txt itself (an app's test suite, a probe), which always builds against it.
include_guard(GLOBAL)

function(_find_dil_is_checkout dir out)
    if(EXISTS "${dir}/dil-use.cmake" AND EXISTS "${dir}/dil/CMakeLists.txt")
        set(${out} TRUE PARENT_SCOPE)
    else()
        set(${out} FALSE PARENT_SCOPE)
    endif()
endfunction()

set(_fd_path "")
set(_fd_from "")
set(_fd_more ON)   # (the loops below end by break(); a variable, not TRUE, so no policy is needed)
if(DIL_ROOT)
    set(_fd_path "${DIL_ROOT}")
    set(_fd_from "-DDIL_ROOT")
elseif(DEFINED ENV{DIL_ROOT} AND NOT "$ENV{DIL_ROOT}" STREQUAL "")
    set(_fd_path "$ENV{DIL_ROOT}")
    set(_fd_from "DIL_ROOT in the environment")
else()
    set(_fd_dir "${CMAKE_CURRENT_SOURCE_DIR}")
    while(_fd_more)
        if(EXISTS "${_fd_dir}/dil-root.txt")
            set(_fd_from "${_fd_dir}/dil-root.txt")
            file(STRINGS "${_fd_dir}/dil-root.txt" _fd_lines)
            foreach(_fd_line IN LISTS _fd_lines)
                string(STRIP "${_fd_line}" _fd_line)
                if(_fd_line AND NOT _fd_line MATCHES "^#")
                    get_filename_component(_fd_path "${_fd_line}" ABSOLUTE BASE_DIR "${_fd_dir}")
                    break()
                endif()
            endforeach()
            if(NOT _fd_path)
                message(FATAL_ERROR "${_fd_from} names no folder")
            endif()
            break()
        endif()
        get_filename_component(_fd_up "${_fd_dir}" DIRECTORY)
        if(_fd_up STREQUAL _fd_dir)
            break()
        endif()
        set(_fd_dir "${_fd_up}")
    endwhile()
endif()

if(NOT _fd_path)
    # 4. a checkout at or above the app, or a dil/ beside one of those folders
    set(_fd_dir "${CMAKE_CURRENT_SOURCE_DIR}")
    while(_fd_more)
        _find_dil_is_checkout("${_fd_dir}" _fd_ok)
        if(_fd_ok)
            set(_fd_path "${_fd_dir}")
            set(_fd_from "a DIL checkout at or above the app")
            break()
        endif()
        _find_dil_is_checkout("${_fd_dir}/dil" _fd_ok)
        if(_fd_ok)
            set(_fd_path "${_fd_dir}/dil")
            set(_fd_from "the dil folder beside the app's folders")
            break()
        endif()
        get_filename_component(_fd_up "${_fd_dir}" DIRECTORY)
        if(_fd_up STREQUAL _fd_dir)
            break()
        endif()
        set(_fd_dir "${_fd_up}")
    endwhile()
    if(NOT _fd_path)
        message(FATAL_ERROR "No DIL checkout for ${CMAKE_CURRENT_SOURCE_DIR}: none named by -DDIL_ROOT, by DIL_ROOT "
                            "in the environment or by a dil-root.txt at or above the app, and none at or above it or "
                            "in a folder named dil beside those. Build with a DIL checkout's build.ps1 / build.sh, or "
                            "say where one is (BUILD.md, \"Which DIL builds an app\").")
    endif()
endif()

get_filename_component(_fd_path "${_fd_path}" ABSOLUTE BASE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
_find_dil_is_checkout("${_fd_path}" _fd_ok)
if(NOT _fd_ok)
    message(FATAL_ERROR "${_fd_from} names ${_fd_path}, which is not a DIL checkout (no dil-use.cmake and "
                        "dil/CMakeLists.txt in it)")
endif()
set(DIL_ROOT "${_fd_path}")
message(STATUS "DIL checkout: ${DIL_ROOT} (${_fd_from})")
if(NOT FIND_DIL_NO_USE)
    include("${DIL_ROOT}/dil-use.cmake")
endif()
