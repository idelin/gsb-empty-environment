cmake_minimum_required(VERSION 3.16)
# Some sandboxed macOS environments ship the Command Line Tools under
# /Library/Developer/CommandLineTools but leave xcode-select unconfigured, so
# /usr/bin/ar and /usr/bin/ranlib are failing xcode-select shims. Prefer the
# real archiver binaries from the Command Line Tools tree when present.
if(APPLE AND NOT CMAKE_AR)
    if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
        set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
            CACHE FILEPATH "Archiver executable" FORCE)
        if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib")
            set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
                CACHE FILEPATH "Ranlib executable" FORCE)
        endif()
    endif()
endif()

project(w05_71c76cf228 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(CRAMFS_GUARD_BUILD_TESTS "Build unit tests and fixtures" ON)
option(CRAMFS_GUARD_BUILD_CLI "Build cramfs_guard_cli" ON)

set(CRAMFS_WARNING_FLAGS -Wall -Wextra -Wpedantic)

# ---------------------------------------------------------------------------
# Static validation library: cramfs_guard
# ---------------------------------------------------------------------------
add_library(cramfs_guard STATIC
    src/crc32.cpp
    src/validator.cpp
    src/report.cpp
)

target_include_directories(cramfs_guard PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
    target_compile_options(cramfs_guard PRIVATE ${CRAMFS_WARNING_FLAGS})
endif()

# ---------------------------------------------------------------------------
# Command line scanner
# ---------------------------------------------------------------------------
if(CRAMFS_GUARD_BUILD_CLI)
    add_executable(cramfs_guard_cli tools/cramfs_guard_cli.cpp)
    target_link_libraries(cramfs_guard_cli PRIVATE cramfs_guard)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
        target_compile_options(cramfs_guard_cli PRIVATE ${CRAMFS_WARNING_FLAGS})
    endif()
endif()

# Downstream integration example (public header + static library).
add_executable(cramfs_guard_example examples/basic_usage.cpp)
target_link_libraries(cramfs_guard_example PRIVATE cramfs_guard)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
    target_compile_options(cramfs_guard_example PRIVATE ${CRAMFS_WARNING_FLAGS})
endif()

# ---------------------------------------------------------------------------
# Unit tests (zero third-party dependencies; tiny built-in framework)
# ---------------------------------------------------------------------------
if(CRAMFS_GUARD_BUILD_TESTS)
    enable_testing()

    add_executable(cramfs_tests
        tests/test_main.cpp
        tests/test_superblock.cpp
        tests/test_traversal.cpp
        tests/test_files.cpp
        tests/test_symlink.cpp
        tests/test_misc.cpp
    )
    target_include_directories(cramfs_tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/support
    )
    target_link_libraries(cramfs_tests PRIVATE cramfs_guard)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
        target_compile_options(cramfs_tests PRIVATE ${CRAMFS_WARNING_FLAGS})
    endif()

    add_test(NAME cramfs_unit_tests COMMAND cramfs_tests)

    # Generates valid + adversarial images used by the CLI end-to-end tests.
    add_executable(cramfs_fixture_gen tools/fixture_gen.cpp)
    target_include_directories(cramfs_fixture_gen PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/support
    )
    target_link_libraries(cramfs_fixture_gen PRIVATE cramfs_guard)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
        target_compile_options(cramfs_fixture_gen PRIVATE ${CRAMFS_WARNING_FLAGS})
    endif()

    set(CRAMFS_FIXTURE_DIR ${CMAKE_BINARY_DIR}/fixtures)
    add_custom_command(
        TARGET cramfs_fixture_gen
        POST_BUILD
        COMMAND $<TARGET_FILE:cramfs_fixture_gen> ${CRAMFS_FIXTURE_DIR}
        COMMENT "Generating CramFS fixtures in ${CRAMFS_FIXTURE_DIR}"
        VERBATIM
    )

    if(CRAMFS_GUARD_BUILD_CLI)
        add_test(NAME cli_help COMMAND cramfs_guard_cli --help)

        add_test(NAME cli_valid_image
                 COMMAND cramfs_guard_cli ${CRAMFS_FIXTURE_DIR}/valid.cramfs)
        add_test(NAME cli_valid_json
                 COMMAND cramfs_guard_cli --json
                         ${CRAMFS_FIXTURE_DIR}/valid.cramfs)

        set(CRAMFS_MALICIOUS_FIXTURES
            bad_magic.cramfs
            crc_bad.cramfs
            parent_cycle.cramfs
            sibling_ring.cramfs
            symlink_escape.cramfs
            offset_oob.cramfs
            bpt_oob.cramfs
            block_overlap.cramfs
        )
        foreach(fixture ${CRAMFS_MALICIOUS_FIXTURES})
            string(REGEX REPLACE "[^A-Za-z0-9]+" "_" test_name "cli_${fixture}")
            add_test(NAME ${test_name}
                     COMMAND cramfs_guard_cli
                             ${CRAMFS_FIXTURE_DIR}/${fixture})
            set_tests_properties(${test_name} PROPERTIES WILL_FAIL TRUE)
        endforeach()
    endif()
endif()
