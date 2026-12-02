cmake_minimum_required(VERSION 3.16)
project(w03_2b7c537a6c CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(XFSGUARD_BUILD_TESTS "Build xfsguard unit tests" ON)
option(XFSGUARD_BUILD_TOOLS "Build xfsguard CLI and sample generator" ON)

# ---------------------------------------------------------------------------
# macOS toolchain robustness.
#
# On hosts where `xcode-select` has no active developer directory, the
# /usr/bin/ar and /usr/bin/ranlib entries are failing shims even though the
# standalone Command Line Tools toolchain (clang/ar) is installed.  When the
# selected C++ compiler resolves into the Command Line Tools bin directory,
# prefer the ar/ranlib shipped next to it.  This is a no-op on Linux and on
# setups that already use a working archiver.
# ---------------------------------------------------------------------------
if(APPLE)
    get_filename_component(_xfs_cxx_real "${CMAKE_CXX_COMPILER}" REALPATH)
    get_filename_component(_xfs_toolchain_bin "${_xfs_cxx_real}" DIRECTORY)
    if(EXISTS "${_xfs_toolchain_bin}/ar" AND
       (NOT CMAKE_AR OR CMAKE_AR MATCHES "^/usr/bin/"))
        set(CMAKE_AR "${_xfs_toolchain_bin}/ar" CACHE FILEPATH
            "Archiver (Command Line Tools)" FORCE)
    endif()
    if(EXISTS "${_xfs_toolchain_bin}/ranlib" AND
       (NOT CMAKE_RANLIB OR CMAKE_RANLIB MATCHES "^/usr/bin/"))
        set(CMAKE_RANLIB "${_xfs_toolchain_bin}/ranlib" CACHE FILEPATH
            "Ranlib (Command Line Tools)" FORCE)
    endif()
endif()

# ---------------------------------------------------------------------------
# Core embeddable static library (pure C++17 standard library).
# ---------------------------------------------------------------------------
add_library(xfsguard STATIC
    src/crc32c.cpp
    src/extent.cpp
    src/superblock.cpp
    src/ag_headers.cpp
    src/btree.cpp
    src/inode.cpp
    src/conflict.cpp
    src/xfsguard.cpp
)

target_include_directories(xfsguard PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
    target_compile_options(xfsguard PRIVATE
        -Wall -Wextra -Wpedantic
    )
endif()

set_target_properties(xfsguard PROPERTIES
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
    POSITION_INDEPENDENT_CODE ON
)

# ---------------------------------------------------------------------------
# Command-line admission scanner.
# ---------------------------------------------------------------------------
if(XFSGUARD_BUILD_TOOLS)
    add_executable(xfsguard_check tools/xfsguard_cli.cpp)
    target_link_libraries(xfsguard_check PRIVATE xfsguard)
    set_target_properties(xfsguard_check PROPERTIES CXX_STANDARD 17)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
        target_compile_options(xfsguard_check PRIVATE -Wall -Wextra -Wpedantic)
    endif()

    # Generates synthetic XFS v5 fixture images used by manual/CTest checks.
    add_executable(xfsguard_mksample tools/xfsguard_mksample.cpp)
    target_include_directories(xfsguard_mksample PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/tests"
    )
    target_link_libraries(xfsguard_mksample PRIVATE xfsguard)
    set_target_properties(xfsguard_mksample PROPERTIES CXX_STANDARD 17)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
        target_compile_options(xfsguard_mksample PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endif()

# ---------------------------------------------------------------------------
# Unit tests (dependency-free custom runner).
# ---------------------------------------------------------------------------
if(XFSGUARD_BUILD_TESTS)
    enable_testing()

    add_executable(xfsguard_tests tests/test_xfsguard.cpp)
    target_include_directories(xfsguard_tests PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/tests"
    )
    target_link_libraries(xfsguard_tests PRIVATE xfsguard)
    set_target_properties(xfsguard_tests PROPERTIES CXX_STANDARD 17)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
        target_compile_options(xfsguard_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()

    add_test(NAME xfsguard_unit_tests COMMAND xfsguard_tests)

    if(XFSGUARD_BUILD_TOOLS)
        set(XFSGUARD_SAMPLE_DIR "${CMAKE_BINARY_DIR}/samples")
        add_test(
            NAME xfsguard_generate_samples
            COMMAND xfsguard_mksample "${XFSGUARD_SAMPLE_DIR}"
        )

        add_test(
            NAME xfsguard_cli_valid_image
            COMMAND xfsguard_check "${XFSGUARD_SAMPLE_DIR}/valid.xfs"
        )
        set_tests_properties(xfsguard_cli_valid_image PROPERTIES
            DEPENDS xfsguard_generate_samples)

        add_test(
            NAME xfsguard_cli_fork_overlap_rejected
            COMMAND xfsguard_check "${XFSGUARD_SAMPLE_DIR}/fork_overlap.xfs"
        )
        set_tests_properties(xfsguard_cli_fork_overlap_rejected PROPERTIES
            WILL_FAIL TRUE DEPENDS xfsguard_generate_samples)

        add_test(
            NAME xfsguard_cli_sibling_cycle_rejected
            COMMAND xfsguard_check "${XFSGUARD_SAMPLE_DIR}/sibling_cycle.xfs"
        )
        set_tests_properties(xfsguard_cli_sibling_cycle_rejected PROPERTIES
            WILL_FAIL TRUE DEPENDS xfsguard_generate_samples)

        add_test(
            NAME xfsguard_cli_phys_overlap_rejected
            COMMAND xfsguard_check "${XFSGUARD_SAMPLE_DIR}/phys_overlap.xfs"
        )
        set_tests_properties(xfsguard_cli_phys_overlap_rejected PROPERTIES
            WILL_FAIL TRUE DEPENDS xfsguard_generate_samples)

        add_test(
            NAME xfsguard_cli_meta_overlap_rejected
            COMMAND xfsguard_check "${XFSGUARD_SAMPLE_DIR}/meta_overlap.xfs"
        )
        set_tests_properties(xfsguard_cli_meta_overlap_rejected PROPERTIES
            WILL_FAIL TRUE DEPENDS xfsguard_generate_samples)
    endif()
endif()
