add_library(winzee SHARED
    dllmain.cpp
    startup.cpp
    hooks.cpp
    taskbar.cpp
    link.cpp
    tray.cpp
    taskband.cpp
    location.cpp
    notification_center.cpp
    network_icon.cpp
    winzee.def
)

target_include_directories(winzee PRIVATE
    ${PROJECT_SOURCE_DIR}/include
)

target_link_libraries(winzee PRIVATE minhook comctl32 shell32 runtimeobject dwmapi gdi32)

set_target_properties(winzee PROPERTIES
    OUTPUT_NAME "winzee"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)
