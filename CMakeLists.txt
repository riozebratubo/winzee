cmake_minimum_required(VERSION 3.22)
project(winzee LANGUAGES CXX C)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Static CRT (/MT, /MTd) — the loader and core DLLs inject into Explorer via
# COM, so they can't depend on debug CRT DLLs that aren't on Explorer's path.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# Windows 11 (10.0.22000) minimum target.
add_compile_definitions(
    _WIN32_WINNT=0x0A00
    NTDDI_VERSION=0x0A00000C
    WINVER=0x0A00
    UNICODE
    _UNICODE
)

# --- MinHook (inline hooking) ---
# If you have MinHook installed via vcpkg, CMake will find it. Otherwise
# FetchContent pulls the source and we build it as a static library.
find_package(minhook CONFIG QUIET)
if(NOT minhook_FOUND)
    include(FetchContent)
    # Pinned to the commit winzee has been built and run with: hooks that run
    # inside Explorer, not whatever master is on the day of a clean build.
    # (A commit id cannot be fetched shallow.) Move it on deliberately.
    FetchContent_Declare(minhook
        GIT_REPOSITORY https://github.com/TsudaKageyu/minhook.git
        GIT_TAG        b4289327718fb9dacf3294a3739db86527e51913   # "Fix trampolines for instructions newly accepted by HDE"
    )
    FetchContent_GetProperties(minhook)
    if(NOT minhook_POPULATED)
        FetchContent_Populate(minhook)
        # Build MinHook from source regardless of whether it ships CMake.
        file(GLOB MINHOOK_SOURCES
            "${minhook_SOURCE_DIR}/src/*.c"
            "${minhook_SOURCE_DIR}/src/hde/*.c"
        )
        add_library(minhook STATIC ${MINHOOK_SOURCES})
        target_include_directories(minhook PUBLIC "${minhook_SOURCE_DIR}/include")
    endif()
endif()

# --- Targets ---
add_subdirectory(src/loader)
add_subdirectory(src/core)
add_subdirectory(src/xaml)
add_subdirectory(src/install)

# The probe tools (tools\), for development: not part of this repository, and
# package\ builds without them. Off unless asked for.
option(WINZEE_BUILD_TOOLS "Build the probe tools under tools/" OFF)
if(WINZEE_BUILD_TOOLS)
    add_subdirectory(tools/linkprobe)
    add_subdirectory(tools/jumpprobe)
    add_subdirectory(tools/progressprobe)
    add_subdirectory(tools/trayrectprobe)
    add_subdirectory(tools/xamlattach)
    add_subdirectory(tools/netprobe)
endif()
