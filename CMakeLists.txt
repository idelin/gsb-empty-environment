cmake_minimum_required(VERSION 3.16)
project(openexr_guard LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# On some minimal macOS environments /usr/bin/ar and /usr/bin/ranlib are
# xcode-select shims that fail without an active developer-tools selection.
# Prefer the real Command Line Tools binaries when present.
if(APPLE)
    if((NOT CMAKE_AR OR CMAKE_AR STREQUAL "/usr/bin/ar") AND
       EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
        set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar")
        set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
            CACHE FILEPATH "Static library archiver" FORCE)
    endif()
    if((NOT CMAKE_RANLIB OR CMAKE_RANLIB STREQUAL "/usr/bin/ranlib") AND
       EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib")
        set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib")
        set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
            CACHE FILEPATH "Static library indexer" FORCE)
    endif()
endif()

# ---------------------------------------------------------------------------
# Static safety inspection library (C++17, standard library only)
# ---------------------------------------------------------------------------
add_library(openexr_guard STATIC
    src/openexr_guard.cpp
    src/exr_scanner.cpp
)
target_include_directories(openexr_guard PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_options(openexr_guard PRIVATE -Wall -Wextra -Wpedantic)

# ---------------------------------------------------------------------------
# Command line scanner for the moderation pipeline / manual verification
# ---------------------------------------------------------------------------
add_executable(exr_guard_cli tools/exr_guard_cli.cpp)
target_link_libraries(exr_guard_cli PRIVATE openexr_guard)
target_compile_options(exr_guard_cli PRIVATE -Wall -Wextra -Wpedantic)

# ---------------------------------------------------------------------------
# Fixture generator: writes valid and malformed .exr samples
# ---------------------------------------------------------------------------
add_executable(gen_exr_samples tools/gen_samples.cpp)
target_include_directories(gen_exr_samples PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
target_compile_options(gen_exr_samples PRIVATE -Wall -Wextra -Wpedantic)

# Deterministic mutation fuzzer (development/robustness tool).
add_executable(exr_guard_fuzz tools/fuzz_scan.cpp)
target_link_libraries(exr_guard_fuzz PRIVATE openexr_guard)
target_compile_options(exr_guard_fuzz PRIVATE -Wall -Wextra -Wpedantic)

# ---------------------------------------------------------------------------
# Unit tests (zero external test dependencies)
# ---------------------------------------------------------------------------
enable_testing()

add_executable(openexr_guard_tests
    tests/test_main.cpp
    tests/test_valid.cpp
    tests/test_magic_version.cpp
    tests/test_header.cpp
    tests/test_windows.cpp
    tests/test_tables.cpp
    tests/test_chunks.cpp
)
target_include_directories(openexr_guard_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/tests
)
target_compile_definitions(openexr_guard_tests PRIVATE
    OPENEXR_GUARD_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/data"
)
target_link_libraries(openexr_guard_tests PRIVATE openexr_guard)
target_compile_options(openexr_guard_tests PRIVATE -Wall -Wextra -Wpedantic)

add_test(NAME unit_tests COMMAND openexr_guard_tests)

# End-to-end CLI checks against freshly generated fixtures.
set(OPENEXR_GUARD_GEN_DIR ${CMAKE_BINARY_DIR}/generated_samples)
add_test(NAME generate_samples COMMAND gen_exr_samples ${OPENEXR_GUARD_GEN_DIR})
add_test(NAME cli_valid_scanline
    COMMAND exr_guard_cli ${OPENEXR_GUARD_GEN_DIR}/valid_scanline.exr)
set_tests_properties(cli_valid_scanline PROPERTIES DEPENDS generate_samples)
add_test(NAME cli_valid_tiled
    COMMAND exr_guard_cli ${OPENEXR_GUARD_GEN_DIR}/valid_tiled.exr)
set_tests_properties(cli_valid_tiled PROPERTIES DEPENDS generate_samples)
add_test(NAME cli_valid_multipart
    COMMAND exr_guard_cli ${OPENEXR_GUARD_GEN_DIR}/valid_multipart.exr)
set_tests_properties(cli_valid_multipart PROPERTIES DEPENDS generate_samples)
add_test(NAME cli_malformed_overlap
    COMMAND exr_guard_cli ${OPENEXR_GUARD_GEN_DIR}/malformed_offset_overlap.exr)
set_tests_properties(cli_malformed_overlap PROPERTIES DEPENDS generate_samples WILL_FAIL TRUE)
add_test(NAME cli_malformed_bad_magic
    COMMAND exr_guard_cli ${OPENEXR_GUARD_GEN_DIR}/malformed_bad_magic.exr)
set_tests_properties(cli_malformed_bad_magic PROPERTIES DEPENDS generate_samples WILL_FAIL TRUE)
