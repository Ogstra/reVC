add_executable(fidelity-compare fidelity-compare.cpp)

target_include_directories(fidelity-compare PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${PROJECT_SOURCE_DIR}/src/extras
)

set_target_properties(fidelity-compare PROPERTIES
    CXX_STANDARD 14
    CXX_STANDARD_REQUIRED ON
)
