cmake_minimum_required(VERSION 3.16)
project(hevc_guard VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "Build type" FORCE)
endif()

option(HEVC_GUARD_BUILD_TESTS "Build hevc_guard unit tests" ON)
option(HEVC_GUARD_BUILD_TOOLS "Build hevcguard CLI and sample generator" ON)
option(HEVC_GUARD_BUILD_EXAMPLES "Build embedding example" ON)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    set(HEVC_GUARD_WARNING_FLAGS
        -Wall -Wextra -Wpedantic -Wshadow
        CACHE INTERNAL "Warning flags for hevc_guard targets")
endif()

# On some macOS sandbox images /usr/bin/ar is the xcode-select shim and
# fails with "No developer tools were found" even when the Command Line Tools
# are installed under /Library/Developer/CommandLineTools. Prefer the real
# archiver there when the default one is not usable.
if(APPLE)
    set(_HG_CLT_AR "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(_HG_CLT_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib")
    if(EXISTS "${_HG_CLT_AR}" AND EXISTS "${_HG_CLT_RANLIB}")
        set(CMAKE_AR "${_HG_CLT_AR}" CACHE FILEPATH "Archiver" FORCE)
        set(CMAKE_RANLIB "${_HG_CLT_RANLIB}" CACHE FILEPATH "Ranlib" FORCE)
    endif()
endif()

# ---------------------------------------------------------------------------
# Embeddable static library: zero external dependencies (C++17 standard lib).
# ---------------------------------------------------------------------------
add_library(hevc_guard STATIC
    src/bit_reader.cpp
    src/parse_common.cpp
    src/nalu.cpp
    src/scaling_list.cpp
    src/st_ref_pic_set.cpp
    src/sps.cpp
    src/pps.cpp
    src/slice.cpp
    src/analyzer.cpp
)

add_library(hevc_guard::hevc_guard ALIAS hevc_guard)

target_include_directories(hevc_guard PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)
target_include_directories(hevc_guard PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)
target_compile_options(hevc_guard PRIVATE ${HEVC_GUARD_WARNING_FLAGS})

# ---------------------------------------------------------------------------
# Tools (defined before tests so add_test can reference their targets).
# ---------------------------------------------------------------------------
if(HEVC_GUARD_BUILD_TOOLS)
    add_executable(hevcguard tools/hevcguard_cli.cpp)
    target_link_libraries(hevcguard PRIVATE hevc_guard)
    target_compile_options(hevcguard PRIVATE ${HEVC_GUARD_WARNING_FLAGS})

    add_executable(gen_samples tools/gen_samples.cpp)
    target_include_directories(gen_samples PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/tests
    )
    target_compile_options(gen_samples PRIVATE ${HEVC_GUARD_WARNING_FLAGS})
endif()

if(HEVC_GUARD_BUILD_EXAMPLES)
    add_executable(hevc_guard_example examples/embed_example.cpp)
    target_link_libraries(hevc_guard_example PRIVATE hevc_guard)
    target_compile_options(hevc_guard_example PRIVATE ${HEVC_GUARD_WARNING_FLAGS})
endif()

# ---------------------------------------------------------------------------
# Unit tests (tiny built-in registry, no third-party test framework).
# ---------------------------------------------------------------------------
if(HEVC_GUARD_BUILD_TESTS)
    enable_testing()

    add_executable(hevc_guard_tests
        tests/main.cpp
        tests/test_bit_reader.cpp
        tests/test_nalu_layer.cpp
        tests/test_required_scenarios.cpp
        tests/test_semantic_checks.cpp
    )
    target_include_directories(hevc_guard_tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/tests
        ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    target_link_libraries(hevc_guard_tests PRIVATE hevc_guard)
    target_compile_options(hevc_guard_tests PRIVATE ${HEVC_GUARD_WARNING_FLAGS})

    add_test(NAME hevc_guard_unit_tests
             COMMAND hevc_guard_tests)

    if(HEVC_GUARD_BUILD_TOOLS)
        set(HEVC_GUARD_SAMPLE_DIR ${CMAKE_BINARY_DIR}/samples)
        add_test(NAME hevc_guard_generate_samples
                 COMMAND gen_samples ${HEVC_GUARD_SAMPLE_DIR})

        add_test(NAME hevc_guard_cli_legal_sample
                 COMMAND hevcguard --json
                     ${HEVC_GUARD_SAMPLE_DIR}/01_legal_sps_pps_idr.h265)
        set_tests_properties(hevc_guard_cli_legal_sample PROPERTIES
            DEPENDS hevc_guard_generate_samples
            WORKING_DIRECTORY ${CMAKE_BINARY_DIR})

        add_test(NAME hevc_guard_cli_attack_samples
                 COMMAND hevcguard
                     ${HEVC_GUARD_SAMPLE_DIR}/02_ue_overflow.h265
                     ${HEVC_GUARD_SAMPLE_DIR}/03_illegal_emulation_prevention.h265
                     ${HEVC_GUARD_SAMPLE_DIR}/05_too_many_st_ref_pic_sets.h265
                     ${HEVC_GUARD_SAMPLE_DIR}/07_tile_overflow.h265
                     ${HEVC_GUARD_SAMPLE_DIR}/09_dangling_sps_reference.h265
                     ${HEVC_GUARD_SAMPLE_DIR}/10_dangling_pps_reference.h265)
        set_tests_properties(hevc_guard_cli_attack_samples PROPERTIES
            DEPENDS hevc_guard_generate_samples
            WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
            WILL_FAIL TRUE)
    endif()
endif()

# ---------------------------------------------------------------------------
# Install rules for embedding / system packaging.
# ---------------------------------------------------------------------------
include(GNUInstallDirs)
install(TARGETS hevc_guard
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
        LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(DIRECTORY include/hevc_guard
        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
