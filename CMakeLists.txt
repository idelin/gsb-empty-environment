cmake_minimum_required(VERSION 3.16)
project(sbc_sip_sdp_security CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# The module is built with the exact strict warning contract required by the
# task: C++17, all warnings enabled and warnings treated as errors.
set(SBC_STRICT_WARNINGS
    -Wall
    -Wextra
    -Wconversion
    -Werror
    -Wpedantic
    -Wsign-conversion
)

option(SBC_BUILD_TESTS "Build the unit test binaries" ON)
option(SBC_BUILD_TOOLS "Build the sbc_audit CLI" ON)

# OBJECT library: the compiled translation units are linked directly into the
# CLI and test binaries. This keeps the build working in minimal toolchain
# images where no standalone archiver (ar) is available/functional. The same
# sources can also be compiled directly with
#   clang++ -std=c++17 -Wall -Wextra -Wconversion -Werror ...
add_library(sbc_security OBJECT
    src/common.cpp
    src/sip.cpp
    src/sdp.cpp
)
target_include_directories(sbc_security PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_options(sbc_security PRIVATE ${SBC_STRICT_WARNINGS})

# Convenience target producing a real static archive when a working archiver
# is available (e.g. normal developer images). It is excluded from the default
# build so the core build never depends on ar.
add_library(sbc_security_archive STATIC EXCLUDE_FROM_ALL
    src/common.cpp
    src/sip.cpp
    src/sdp.cpp
)
target_include_directories(sbc_security_archive PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_options(sbc_security_archive PRIVATE ${SBC_STRICT_WARNINGS})

if(SBC_BUILD_TOOLS)
    add_executable(sbc_audit tools/sbc_audit.cpp)
    target_link_libraries(sbc_audit PRIVATE sbc_security)
    target_compile_options(sbc_audit PRIVATE ${SBC_STRICT_WARNINGS})
endif()

if(SBC_BUILD_TESTS)
    enable_testing()

    foreach(test_name test_sip test_sdp test_stream)
        add_executable(${test_name} tests/${test_name}.cpp)
        target_link_libraries(${test_name} PRIVATE sbc_security)
        target_include_directories(${test_name} PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/tests)
        target_compile_options(${test_name} PRIVATE ${SBC_STRICT_WARNINGS})
        add_test(NAME ${test_name} COMMAND ${test_name})
    endforeach()

    if(SBC_BUILD_TOOLS)
        set(FIXTURE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures)

        add_test(NAME cli_good_invite
                 COMMAND sbc_audit "${FIXTURE_DIR}/good_invite.sip")
        add_test(NAME cli_good_dtls_sdp
                 COMMAND sbc_audit --sdp "${FIXTURE_DIR}/good_dtls.sdp")
        add_test(NAME cli_attack_cl_smuggle
                 COMMAND sbc_audit "${FIXTURE_DIR}/attack_cl_smuggle.sip")
        set_tests_properties(cli_attack_cl_smuggle PROPERTIES WILL_FAIL TRUE)
        add_test(NAME cli_attack_plaintext_sdp
                 COMMAND sbc_audit "${FIXTURE_DIR}/attack_plaintext_sdp.sip")
        set_tests_properties(cli_attack_plaintext_sdp PROPERTIES WILL_FAIL TRUE)
        add_test(NAME cli_attack_unencrypted_srtp
                 COMMAND sbc_audit --sdp
                 "${FIXTURE_DIR}/attack_unencrypted_srtp.sdp")
        set_tests_properties(cli_attack_unencrypted_srtp PROPERTIES WILL_FAIL TRUE)
        add_test(NAME cli_attack_cseq_rollback_stream
                 COMMAND sbc_audit "${FIXTURE_DIR}/attack_cseq_rollback.sip")
        set_tests_properties(cli_attack_cseq_rollback_stream PROPERTIES WILL_FAIL TRUE)
        add_test(NAME cli_cross_origin_default_allows_public
                 COMMAND sbc_audit "${FIXTURE_DIR}/attack_cross_origin.sip")
        add_test(NAME cli_cross_origin_allowlist_blocks
                 COMMAND sbc_audit --allow-host core.example
                 "${FIXTURE_DIR}/attack_cross_origin.sip")
        set_tests_properties(cli_cross_origin_allowlist_blocks
                             PROPERTIES WILL_FAIL TRUE)
    endif()
endif()
