cmake_minimum_required(VERSION 3.16)

# On sandboxed macOS hosts /usr/bin/ar and /usr/bin/ranlib can be
# xcode-select shims that fail without a GUI/Xcode selection. Prefer the
# real Command Line Tools binaries when present; no effect on other platforms.
if(APPLE AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
        CACHE FILEPATH "Static library archiver" FORCE)
    set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
        CACHE FILEPATH "Static library ranlib" FORCE)
endif()

project(somgate VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE "Release" CACHE STRING "Build type" FORCE)
endif()

option(SOMGATE_BUILD_TESTS "Build somgate test suite" ON)
option(SOMGATE_WERROR "Treat compiler warnings as errors" OFF)

# ---------------------------------------------------------------------------
# Core static library: pure C++17 standard library, no third-party deps.
# ---------------------------------------------------------------------------
add_library(somgate STATIC
    src/som_audit.cpp
    src/c_api.cpp
)
add_library(somgate::somgate ALIAS somgate)

target_include_directories(somgate PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)
target_compile_features(somgate PUBLIC cxx_std_17)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(somgate PRIVATE
        -Wall -Wextra -Wpedantic -Wshadow
        $<$<BOOL:${SOMGATE_WERROR}>:-Werror>
    )
endif()

# ---------------------------------------------------------------------------
# Command line gateway tool: `somgate audit <file...>`.
# ---------------------------------------------------------------------------
add_executable(somgate_cli tools/somgate_cli.cpp)
set_target_properties(somgate_cli PROPERTIES OUTPUT_NAME somgate)
target_link_libraries(somgate_cli PRIVATE somgate)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(somgate_cli PRIVATE
        -Wall -Wextra -Wpedantic -Wshadow
        $<$<BOOL:${SOMGATE_WERROR}>:-Werror>
    )
endif()

# Convenience aliases for operators/automation looking for som-audit/som-check.
foreach(alias_name som-audit som-check)
    add_custom_command(TARGET somgate_cli POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E create_symlink
                $<TARGET_FILE_NAME:somgate_cli> ${alias_name}
        WORKING_DIRECTORY $<TARGET_FILE_DIR:somgate_cli>
        COMMENT "Creating ${alias_name} alias to somgate")
endforeach()

# ---------------------------------------------------------------------------
# Tests (self-contained, no framework) + CTest.
# ---------------------------------------------------------------------------
if(SOMGATE_BUILD_TESTS)
    enable_testing()
    add_executable(somgate_tests tests/test_som_gate.cpp)
    target_link_libraries(somgate_tests PRIVATE somgate)
    target_include_directories(somgate_tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_compile_definitions(somgate_tests PRIVATE
        SOMGATE_CLI_PATH="$<TARGET_FILE:somgate_cli>")
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(somgate_tests PRIVATE
            -Wall -Wextra -Wpedantic -Wshadow
            $<$<BOOL:${SOMGATE_WERROR}>:-Werror>
        )
    endif()

    add_test(NAME somgate_unit COMMAND somgate_tests)
    add_test(NAME somgate_cli_help COMMAND somgate_cli --help)
    add_test(NAME somgate_cli_version COMMAND somgate_cli --version)

    # Developer utility: regenerate deterministic samples/ fixtures.
    add_executable(somgate_make_samples tools/make_samples.cpp)
    target_link_libraries(somgate_make_samples PRIVATE somgate)
    target_include_directories(somgate_make_samples PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_SOURCE_DIR}/tests)
endif()

# ---------------------------------------------------------------------------
# Install / embedding support.
# ---------------------------------------------------------------------------
include(GNUInstallDirs)
install(TARGETS somgate somgate_cli
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
