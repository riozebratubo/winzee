add_library(winzee_loader SHARED
    dllmain.cpp
    loader.def
)

target_include_directories(winzee_loader PRIVATE
    ${PROJECT_SOURCE_DIR}/include
)

target_link_libraries(winzee_loader PRIVATE ole32)

set_target_properties(winzee_loader PROPERTIES
    OUTPUT_NAME "winzee_loader"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)
