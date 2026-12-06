add_executable(cbfs_unit_tests
    test_cbfs.cpp
)

target_link_libraries(cbfs_unit_tests PRIVATE cbfs_audit)
target_include_directories(cbfs_unit_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_SOURCE_DIR}/src
)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(cbfs_unit_tests PRIVATE
        -Wall -Wextra -Wpedantic -Wshadow
    )
endif()

add_test(NAME cbfs_unit_tests COMMAND cbfs_unit_tests)

# Convenience target: build and run the unit suite.
add_custom_target(run_cbfs_tests
    COMMAND cbfs_unit_tests
    DEPENDS cbfs_unit_tests
    WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
    USES_TERMINAL
)
