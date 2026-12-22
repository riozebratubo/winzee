# winzee_xaml.dll: loaded into ShellExperienceHost through XAML Diagnostics
# (see main.cpp). C++/WinRT from the Windows SDK; MinHook for the registry
# answer that keeps XAML's composition diagnostics off.
add_library(winzee_xaml SHARED
    main.cpp
    winzee_xaml.def
)

target_compile_options(winzee_xaml PRIVATE /EHsc /bigobj)
target_link_libraries(winzee_xaml PRIVATE minhook runtimeobject ole32 advapi32 dwmapi user32)

set_target_properties(winzee_xaml PROPERTIES
    OUTPUT_NAME "winzee_xaml"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)
