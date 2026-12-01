cmake_minimum_required(VERSION 3.16)
# Some macOS build images expose the compiler through direct symlinks into the
# Command Line Tools, while /usr/bin/ar and /usr/bin/ranlib remain
# xcode-select shims that fail when no Xcode developer directory is selected.
# Prefer the real archiver/ranlib from the Command Line Tools in that case.
if(APPLE)
    set(_SEGATE_CLT_BIN "/Library/Developer/CommandLineTools/usr/bin")
    if(EXISTS "${_SEGATE_CLT_BIN}/ar" AND EXISTS "${_SEGATE_CLT_BIN}/ranlib")
        set(CMAKE_AR "${_SEGATE_CLT_BIN}/ar" CACHE FILEPATH "Static archive tool" FORCE)
        set(CMAKE_RANLIB "${_SEGATE_CLT_BIN}/ranlib" CACHE FILEPATH "Archive index tool" FORCE)
    endif()
endif()

project(sepolicy_gate LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(SEGATE_BUILD_CLI "Build the sepolicy-gate command line tool" ON)
option(SEGATE_BUILD_TESTS "Build the unit test suite and register CTest tests" ON)
option(SEGATE_BUILD_EXAMPLES "Build the library API embedding example" ON)

# The library is held to the release gate warning contract: the exact flags
# requested by the task, with every warning treated as an error.
add_library(sepolicy_gate STATIC
    src/policy.cpp
    src/tokenizer.cpp
    src/parser.cpp
    src/model.cpp
    src/analyzer.cpp
    src/gate.cpp
)

target_include_directories(sepolicy_gate PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
)

target_compile_options(sepolicy_gate PRIVATE
    -std=c++17
    -Wall
    -Wextra
    -Wconversion
    -Werror
)

# Public headers are also checked by themselves under the same contract via
# the targets that include them; no third-party dependencies are used.

if(SEGATE_BUILD_CLI)
    add_executable(sepolicy-gate tools/sepolicy_gate_cli.cpp)
    target_link_libraries(sepolicy-gate PRIVATE sepolicy_gate)
    target_compile_options(sepolicy-gate PRIVATE
        -std=c++17 -Wall -Wextra -Wconversion -Werror)
endif()

if(SEGATE_BUILD_EXAMPLES)
    add_executable(sepolicy_gate_demo examples/api_quickstart.cpp)
    target_link_libraries(sepolicy_gate_demo PRIVATE sepolicy_gate)
    target_compile_options(sepolicy_gate_demo PRIVATE
        -std=c++17 -Wall -Wextra -Wconversion -Werror)
endif()

if(SEGATE_BUILD_TESTS)
    enable_testing()

    add_executable(sepolicy_unit_tests
        tests/test_framework.cpp
        tests/test_helpers.cpp
        tests/test_parser.cpp
        tests/test_neverallow.cpp
        tests/test_escape_graph.cpp
        tests/test_audit.cpp
        tests/test_main.cpp
    )
    target_link_libraries(sepolicy_unit_tests PRIVATE sepolicy_gate)
    target_compile_options(sepolicy_unit_tests PRIVATE
        -std=c++17 -Wall -Wextra -Wconversion -Werror)
    target_compile_definitions(sepolicy_unit_tests PRIVATE
        SEGATE_EXAMPLES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/examples/policies")

    add_test(NAME unit_tests COMMAND sepolicy_unit_tests)

    if(SEGATE_BUILD_EXAMPLES)
        add_test(NAME api_quickstart_embedded
            COMMAND "$<TARGET_FILE:sepolicy_gate_demo>")
        add_test(NAME api_quickstart_file
            COMMAND "$<TARGET_FILE:sepolicy_gate_demo>"
                    "${CMAKE_CURRENT_SOURCE_DIR}/examples/policies/compliant_minimal.te")
    endif()

    set(CLI_CHECK "${CMAKE_CURRENT_SOURCE_DIR}/tests/cli_check.sh")
    set(POLICY_DIR "${CMAKE_CURRENT_SOURCE_DIR}/examples/policies")

    if(SEGATE_BUILD_CLI)
        add_test(NAME cli_compliant_minimal
            COMMAND sh "${CLI_CHECK}" "$<TARGET_FILE:sepolicy-gate>"
                    "${POLICY_DIR}/compliant_minimal.te" 0 "" true)
        add_test(NAME cli_neverallow_attribute
            COMMAND sh "${CLI_CHECK}" "$<TARGET_FILE:sepolicy-gate>"
                    "${POLICY_DIR}/neverallow_attribute_violation.te" 1
                    NEVERALLOW_VIOLATION false)
        add_test(NAME cli_two_hop_escape
            COMMAND sh "${CLI_CHECK}" "$<TARGET_FILE:sepolicy-gate>"
                    "${POLICY_DIR}/two_hop_escape.te" 1
                    PRIV_ESCAPE_PATH false)
        add_test(NAME cli_permissive_httpd
            COMMAND sh "${CLI_CHECK}" "$<TARGET_FILE:sepolicy-gate>"
                    "${POLICY_DIR}/permissive_httpd.te" 1
                    PERMISSIVE_RESTRICTED_DOMAIN false)
        add_test(NAME cli_mcs_cross_tenant
            COMMAND sh "${CLI_CHECK}" "$<TARGET_FILE:sepolicy-gate>"
                    "${POLICY_DIR}/mcs_cross_tenant.te" 1
                    MCS_CROSS_TENANT_FLOW false)
        add_test(NAME cli_mcs_compliant
            COMMAND sh "${CLI_CHECK}" "$<TARGET_FILE:sepolicy-gate>"
                    "${POLICY_DIR}/mcs_compliant.te" 0 "" true)
        add_test(NAME cli_injection_ptrace
            COMMAND sh "${CLI_CHECK}" "$<TARGET_FILE:sepolicy-gate>"
                    "${POLICY_DIR}/injection_ptrace.te" 1
                    PRIV_ESCAPE_PATH false)
        add_test(NAME cli_policy_control
            COMMAND sh "${CLI_CHECK}" "$<TARGET_FILE:sepolicy-gate>"
                    "${POLICY_DIR}/policy_self_modification.te" 1
                    PRIV_ESCAPE_PATH false)
    endif()
endif()
