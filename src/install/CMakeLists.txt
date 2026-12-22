add_executable(winzee_install main.cpp)

target_include_directories(winzee_install PRIVATE
    ${PROJECT_SOURCE_DIR}/include
)

set_target_properties(winzee_install PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

target_link_libraries(winzee_install PRIVATE shell32 advapi32 ole32)
