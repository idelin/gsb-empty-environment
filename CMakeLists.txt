cmake_minimum_required(VERSION 3.16)
project(aries_recovery VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# ---------------------------------------------------------------------------
# ARIES crash-recovery library (C++17, zero external dependencies)
# ---------------------------------------------------------------------------
add_library(aries STATIC
    src/slot_page.cpp
    src/log_record.cpp
    src/wal.cpp
    src/page_file.cpp
    src/page_manager.cpp
    src/recovery.cpp
    src/database.cpp
)
add_library(aries::aries ALIAS aries)

target_include_directories(aries PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)
target_compile_features(aries PUBLIC cxx_std_17)

set(ARIES_WARNING_FLAGS
    -Wall
    -Wextra
    -Wconversion
    -Werror
)
target_compile_options(aries PRIVATE ${ARIES_WARNING_FLAGS})

# ---------------------------------------------------------------------------
# Tests
# ---------------------------------------------------------------------------
option(ARIES_BUILD_TESTS "Build ARIES test suite" ON)
option(ARIES_BUILD_EXAMPLES "Build ARIES examples" ON)

if(ARIES_BUILD_TESTS)
    enable_testing()

    add_executable(aries_tests
        tests/test_main.cpp
        tests/test_slot_page.cpp
        tests/test_wal.cpp
        tests/test_recovery.cpp
        tests/test_nested_crash.cpp
    )
    target_link_libraries(aries_tests PRIVATE aries)
    target_compile_options(aries_tests PRIVATE ${ARIES_WARNING_FLAGS})

    add_test(NAME aries_unit_tests COMMAND aries_tests)
    set_tests_properties(aries_unit_tests PROPERTIES TIMEOUT 900)

    # Separate, slower multi-round nested-crash stress binary is also built
    # from the same runner with the stress filter.
    add_test(NAME aries_nested_crash_stress
             COMMAND aries_tests --suite=nested_crash)
    set_tests_properties(aries_nested_crash_stress PROPERTIES TIMEOUT 900)
endif()

if(ARIES_BUILD_EXAMPLES)
    add_executable(aries_quickstart examples/quickstart.cpp)
    target_link_libraries(aries_quickstart PRIVATE aries)
    target_compile_options(aries_quickstart PRIVATE ${ARIES_WARNING_FLAGS})
    add_test(NAME aries_quickstart COMMAND aries_quickstart)
    set_tests_properties(aries_quickstart PROPERTIES TIMEOUT 120)
endif()

# ---------------------------------------------------------------------------
# Install / import support
# ---------------------------------------------------------------------------
include(GNUInstallDirs)
install(TARGETS aries
    EXPORT ariesTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})

include(CMakePackageConfigHelpers)
configure_package_config_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/cmake/ariesConfig.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/ariesConfig.cmake
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/aries
)
write_basic_package_version_file(
    ${CMAKE_CURRENT_BINARY_DIR}/ariesConfigVersion.cmake
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion
)
install(FILES
    ${CMAKE_CURRENT_BINARY_DIR}/ariesConfig.cmake
    ${CMAKE_CURRENT_BINARY_DIR}/ariesConfigVersion.cmake
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/aries
)
export(EXPORT ariesTargets
    FILE ${CMAKE_CURRENT_BINARY_DIR}/ariesTargets.cmake
    NAMESPACE aries::
)
install(EXPORT ariesTargets
    FILE ariesTargets.cmake
    NAMESPACE aries::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/aries
)
