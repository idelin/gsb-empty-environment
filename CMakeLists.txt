cmake_minimum_required(VERSION 3.16)
project(w03_f89b5469a6 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    add_compile_options(-Wall -Wextra -Wpedantic -Wshadow)
endif()

# ---------------------------------------------------------------------------
# Zero-dependency UFS2 audit library (C++17 standard library only).
# ---------------------------------------------------------------------------
add_library(ufs2_audit STATIC
    src/crc32c.cpp
    src/auditor.cpp
)
add_library(ufs2_audit::ufs2_audit ALIAS ufs2_audit)

target_include_directories(ufs2_audit PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
target_compile_features(ufs2_audit PUBLIC cxx_std_17)

# ---------------------------------------------------------------------------
# Command-line admission gate.
# ---------------------------------------------------------------------------
add_executable(ufs2_audit_cli src/cli.cpp)
target_link_libraries(ufs2_audit_cli PRIVATE ufs2_audit)
target_compile_features(ufs2_audit_cli PRIVATE cxx_std_17)

# ---------------------------------------------------------------------------
# Unit tests (tiny built-in runner; no third-party framework).
# ---------------------------------------------------------------------------
enable_testing()

add_executable(ufs2_unit_tests tests/test_main.cpp)
target_link_libraries(ufs2_unit_tests PRIVATE ufs2_audit)
target_include_directories(ufs2_unit_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests"
)
target_compile_features(ufs2_unit_tests PRIVATE cxx_std_17)

add_test(NAME ufs2_unit_tests COMMAND ufs2_unit_tests)

# Generate the five required scenario images plus extras, then exercise the
# real CLI end-to-end through ctest.
set(UFS2_FIXTURE_DIR "${CMAKE_BINARY_DIR}/fixtures")
file(MAKE_DIRECTORY "${UFS2_FIXTURE_DIR}")
add_test(
    NAME ufs2_gen_fixtures
    COMMAND ufs2_unit_tests --gen-fixtures "${UFS2_FIXTURE_DIR}"
)

add_test(
    NAME cli_legal_triple_indirect
    COMMAND ufs2_audit_cli "${UFS2_FIXTURE_DIR}/legal_triple_indirect.img"
)
set_tests_properties(cli_legal_triple_indirect PROPERTIES
    DEPENDS ufs2_gen_fixtures
    WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
)

add_test(
    NAME cli_crc_mismatch_rejected
    COMMAND ufs2_audit_cli "${UFS2_FIXTURE_DIR}/crc_mismatch.img"
)
set_tests_properties(cli_crc_mismatch_rejected PROPERTIES
    DEPENDS ufs2_gen_fixtures
    WILL_FAIL TRUE
    WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
)

add_test(
    NAME cli_indirect_cycle_rejected
    COMMAND ufs2_audit_cli "${UFS2_FIXTURE_DIR}/indirect_cycle.img"
)
set_tests_properties(cli_indirect_cycle_rejected PROPERTIES
    DEPENDS ufs2_gen_fixtures
    WILL_FAIL TRUE
    WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
)

add_test(
    NAME cli_cross_inode_conflict_rejected
    COMMAND ufs2_audit_cli "${UFS2_FIXTURE_DIR}/cross_inode_conflict.img"
)
set_tests_properties(cli_cross_inode_conflict_rejected PROPERTIES
    DEPENDS ufs2_gen_fixtures
    WILL_FAIL TRUE
    WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
)

add_test(
    NAME cli_bitmap_ghost_rejected
    COMMAND ufs2_audit_cli "${UFS2_FIXTURE_DIR}/bitmap_ghost.img"
)
set_tests_properties(cli_bitmap_ghost_rejected PROPERTIES
    DEPENDS ufs2_gen_fixtures
    WILL_FAIL TRUE
    WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
)

add_test(NAME cli_help COMMAND ufs2_audit_cli --help)
