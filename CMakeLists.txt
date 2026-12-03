cmake_minimum_required(VERSION 3.16)

# On some macOS images the /usr/bin/ar and /usr/bin/ranlib launcher shims fail
# because the Command Line Tools are not registered with xcode-select, while the
# real binaries live next to the working clang. Prefer those real archivers
# before compiler/tool detection runs. An explicit -DCMAKE_AR always wins.
if(APPLE AND NOT CMAKE_AR)
    set(_ar_candidates
        "/Library/Developer/CommandLineTools/usr/bin/ar"
        "/Applications/Xcode.app/Contents/Developer/Toolchains/XcodeDefault.xctoolchain/usr/bin/ar"
        "/opt/homebrew/bin/ar")
    foreach(_ar_candidate IN LISTS _ar_candidates)
        if(EXISTS "${_ar_candidate}")
            set(CMAKE_AR "${_ar_candidate}" CACHE FILEPATH "Static archive tool" FORCE)
            get_filename_component(_ar_dir "${_ar_candidate}" DIRECTORY)
            if(EXISTS "${_ar_dir}/ranlib")
                set(CMAKE_RANLIB "${_ar_dir}/ranlib" CACHE FILEPATH "Archive indexer" FORCE)
            endif()
            message(STATUS "Using archiver: ${CMAKE_AR}")
            break()
        endif()
    endforeach()
    unset(_ar_candidates)
    unset(_ar_dir)
endif()

project(w04_c1cda501f4 LANGUAGES CXX VERSION 1.0.0)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(ARINC653_BUILD_TESTS "Build ARINC 653 verification library tests" ON)
option(ARINC653_BUILD_EXAMPLES "Build ARINC 653 integration examples" ON)
option(ARINC653_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type" FORCE)
endif()

# ---------------------------------------------------------------------------
# Embeddable C++17 configuration verification library
# ---------------------------------------------------------------------------
add_library(arinc653_verify STATIC
    src/json.cpp
    src/report.cpp
    src/types.cpp
    src/config.cpp
    src/check_common.cpp
    src/check_memory.cpp
    src/check_schedule.cpp
    src/check_ports.cpp
    src/check_hm.cpp
    src/check_cascade.cpp
    src/validator.cpp
    src/loader_service.cpp
)
add_library(arinc653::verify ALIAS arinc653_verify)

target_include_directories(arinc653_verify
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)
target_compile_features(arinc653_verify PUBLIC cxx_std_17)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(arinc653_verify PRIVATE -Wall -Wextra -Wpedantic)
    if(ARINC653_WARNINGS_AS_ERRORS)
        target_compile_options(arinc653_verify PRIVATE -Werror)
    endif()
endif()

# ---------------------------------------------------------------------------
# Command-line verification tool (avionics integration build entry point)
# ---------------------------------------------------------------------------
add_executable(a653_validate tools/a653_validate.cpp)
target_link_libraries(a653_validate PRIVATE arinc653::verify)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(a653_validate PRIVATE -Wall -Wextra -Wpedantic)
    if(ARINC653_WARNINGS_AS_ERRORS)
        target_compile_options(a653_validate PRIVATE -Werror)
    endif()
endif()

# ---------------------------------------------------------------------------
# Partition loading service integration example
# ---------------------------------------------------------------------------
if(ARINC653_BUILD_EXAMPLES)
    add_executable(arinc653_loader_example examples/loader_service_example.cpp)
    target_link_libraries(arinc653_loader_example PRIVATE arinc653::verify)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(arinc653_loader_example PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endif()

# ---------------------------------------------------------------------------
# Tests (no external test framework) + CLI contract tests via CTest
# ---------------------------------------------------------------------------
if(ARINC653_BUILD_TESTS)
    enable_testing()

    add_executable(arinc653_unit_tests tests/test_arinc653.cpp)
    target_link_libraries(arinc653_unit_tests PRIVATE arinc653::verify)
    target_compile_definitions(arinc653_unit_tests PRIVATE
        ARINC653_TEST_CONFIG_DIR="${CMAKE_CURRENT_SOURCE_DIR}/examples/configs")
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(arinc653_unit_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME arinc653_unit_tests COMMAND arinc653_unit_tests)

    set(ARINC653_CONFIG_DIR "${CMAKE_CURRENT_SOURCE_DIR}/examples/configs")
    add_test(NAME cli_valid_system
             COMMAND a653_validate "${ARINC653_CONFIG_DIR}/valid_system.json")
    add_test(NAME cli_json_report
             COMMAND a653_validate --format json "${ARINC653_CONFIG_DIR}/valid_system.json")
    add_test(NAME cli_help COMMAND a653_validate --help)

    foreach(bad_config
        bad_memory_overlap
        bad_schedule
        bad_ports
        bad_hm
        bad_cascade
        bad_syntax)
        add_test(NAME "cli_${bad_config}"
                 COMMAND a653_validate "${ARINC653_CONFIG_DIR}/${bad_config}.json")
        set_tests_properties("cli_${bad_config}" PROPERTIES WILL_FAIL TRUE)
    endforeach()

    add_test(NAME cli_strict_flow_blocks
             COMMAND a653_validate --strict-flow "${ARINC653_CONFIG_DIR}/valid_system.json")
    set_tests_properties(cli_strict_flow_blocks PROPERTIES WILL_FAIL TRUE)

    add_test(NAME cli_simulate_load_valid
             COMMAND a653_validate --simulate-load "${ARINC653_CONFIG_DIR}/valid_system.json")
endif()

# ---------------------------------------------------------------------------
# Build-time configuration verification hook for downstream integrators
# ---------------------------------------------------------------------------
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/Arinc653Build.cmake")
arinc653_validate_config(
    TARGET arinc653_verify_valid_sample
    CONFIG "${CMAKE_CURRENT_SOURCE_DIR}/examples/configs/valid_system.json")

# ---------------------------------------------------------------------------
# Install / export so the library can be embedded via find_package()
# ---------------------------------------------------------------------------
include(GNUInstallDirs)

install(TARGETS arinc653_verify
        EXPORT arinc653Targets
        ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
        LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}")

install(TARGETS a653_validate
        RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")

install(DIRECTORY include/
        DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}"
        FILES_MATCHING PATTERN "*.hpp")

install(EXPORT arinc653Targets
        NAMESPACE arinc653::
        FILE Arinc653VerifyTargets.cmake
        DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/arinc653")

configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/Arinc653Config.cmake.in"
    "${CMAKE_CURRENT_BINARY_DIR}/Arinc653Config.cmake"
    @ONLY)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/Arinc653Config.cmake"
        DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/arinc653")
