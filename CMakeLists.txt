cmake_minimum_required(VERSION 3.16)
project(w06_15bd3d10c2 CXX)

# On macOS the /usr/bin/ar and /usr/bin/ranlib stubs are xcode-select shims
# that can fail in stripped-down environments.  Prefer the real archiver
# shipped with the Command Line Tools when it is present; elsewhere fall back
# to whatever `ar`/`ranlib` CMake finds on PATH.
find_program(RPMSCAN_AR_EXECUTABLE NAMES ar
    HINTS /Library/Developer/CommandLineTools/usr/bin)
find_program(RPMSCAN_RANLIB_EXECUTABLE NAMES ranlib
    HINTS /Library/Developer/CommandLineTools/usr/bin)
if(RPMSCAN_AR_EXECUTABLE)
    set(CMAKE_AR "${RPMSCAN_AR_EXECUTABLE}" CACHE FILEPATH "Archiver" FORCE)
endif()
if(RPMSCAN_RANLIB_EXECUTABLE)
    set(CMAKE_RANLIB "${RPMSCAN_RANLIB_EXECUTABLE}" CACHE FILEPATH "Ranlib" FORCE)
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

set(RPM_SCAN_WARNING_FLAGS -Wall -Wextra -Wpedantic)

# Embeddable static detection library (pure C++17, no third-party deps).
add_library(rpmscan STATIC
    src/sha256.cpp
    src/rpm_scanner.cpp
)
target_include_directories(rpmscan PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_options(rpmscan PRIVATE ${RPM_SCAN_WARNING_FLAGS})
set_target_properties(rpmscan PROPERTIES POSITION_INDEPENDENT_CODE ON)

# Command line scanner for admission-gateway / artifact-scanner hosts.
add_executable(rpmscan_cli tools/rpmscan_cli.cpp)
target_link_libraries(rpmscan_cli PRIVATE rpmscan)
target_compile_options(rpmscan_cli PRIVATE ${RPM_SCAN_WARNING_FLAGS})

# Self-contained unit tests (in-memory fixture catalogue).
add_executable(rpmscan_tests tests/test_rpmscan.cpp)
target_link_libraries(rpmscan_tests PRIVATE rpmscan)
target_include_directories(rpmscan_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/tests
)
target_compile_definitions(rpmscan_tests PRIVATE
    RPMTEST_FIXTURES_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures\"
)
target_compile_options(rpmscan_tests PRIVATE ${RPM_SCAN_WARNING_FLAGS})

# Generates tests/fixtures/*.rpm + manifest.tsv from the shared catalogue.
add_executable(rpmscan_gen_fixtures tools/gen_fixtures.cpp)
target_link_libraries(rpmscan_gen_fixtures PRIVATE rpmscan)
target_include_directories(rpmscan_gen_fixtures PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/tests
)
target_compile_options(rpmscan_gen_fixtures PRIVATE ${RPM_SCAN_WARNING_FLAGS})

enable_testing()

add_test(NAME unit_tests COMMAND rpmscan_tests)

# Black-box CLI checks; the script regenerates fixtures via the generator
# passed as its third argument when the manifest is missing/stale-safe.
add_test(
    NAME cli_fixtures
    COMMAND /bin/sh
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/run_cli_checks.sh
            $<TARGET_FILE:rpmscan_cli>
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures
            $<TARGET_FILE:rpmscan_gen_fixtures>
)

add_custom_target(fixtures
    COMMAND rpmscan_gen_fixtures ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures
    DEPENDS rpmscan_gen_fixtures
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
    COMMENT "Generating RPM fixture samples and manifest"
    VERBATIM
)
