cmake_minimum_required(VERSION 3.16)

# Some macOS environments expose /usr/bin/ar as the xcode-select shim, which
# fails when no GUI Xcode/CLT selection is active. Prefer the real Command
# Line Tools archiver when it is present.
if(APPLE AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
        CACHE FILEPATH "Archiver" FORCE)
    set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
        CACHE FILEPATH "Ranlib" FORCE)
endif()

project(gsb_pkinit_verify LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(GSB_BUILD_TESTS "Build the unit test runner" ON)
option(GSB_BUILD_TOOLS "Build the inspection CLI and sample generator" ON)

# The task mandates: -std=c++17 -Wall -Wextra -Wconversion -Werror.
add_library(gsb_warnings INTERFACE)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(gsb_warnings INTERFACE
        -Wall
        -Wextra
        -Wconversion
        -Werror
    )
endif()

add_library(gsb_pkinit STATIC
    src/der.cpp
    src/oid.cpp
    src/sid.cpp
    src/certificate.cpp
    src/policy.cpp
)
target_include_directories(gsb_pkinit PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)
target_compile_features(gsb_pkinit PUBLIC cxx_std_17)
target_link_libraries(gsb_pkinit PRIVATE gsb_warnings)

add_library(gsb_pkinit::gsb_pkinit ALIAS gsb_pkinit)

if(GSB_BUILD_TESTS)
    enable_testing()

    add_library(gsb_test_support STATIC tests/cert_builder.cpp)
    target_include_directories(gsb_test_support PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/tests
    )
    target_compile_features(gsb_test_support PUBLIC cxx_std_17)
    target_link_libraries(gsb_test_support PUBLIC gsb_pkinit)
    target_link_libraries(gsb_test_support PRIVATE gsb_warnings)

    add_executable(pkinit_tests
        tests/test_main.cpp
        tests/test_der.cpp
        tests/test_oid_sid.cpp
        tests/test_certificate.cpp
        tests/test_policy.cpp
    )
    target_compile_features(pkinit_tests PRIVATE cxx_std_17)
    target_link_libraries(pkinit_tests PRIVATE gsb_test_support gsb_warnings)
    add_test(NAME unit_tests COMMAND pkinit_tests)
endif()

if(GSB_BUILD_TOOLS)
    add_executable(pkinit_inspect tools/pkinit_inspect.cpp)
    target_compile_features(pkinit_inspect PRIVATE cxx_std_17)
    target_link_libraries(pkinit_inspect PRIVATE gsb_pkinit gsb_warnings)

    if(GSB_BUILD_TESTS)
        add_executable(pkinit_gen_samples tools/gen_samples.cpp)
        target_compile_features(pkinit_gen_samples PRIVATE cxx_std_17)
        target_link_libraries(pkinit_gen_samples PRIVATE gsb_test_support gsb_warnings)

        set(GSB_SAMPLE_DIR ${CMAKE_BINARY_DIR}/samples)
        file(MAKE_DIRECTORY ${GSB_SAMPLE_DIR})
        add_test(NAME generate_samples
                 COMMAND pkinit_gen_samples ${GSB_SAMPLE_DIR})

        add_test(NAME cli_inspect_ok
                 COMMAND pkinit_inspect ${GSB_SAMPLE_DIR}/sample_ok.der
                                        ${GSB_SAMPLE_DIR}/account_admin.txt
                                        --expect-code Ok)
        set_tests_properties(cli_inspect_ok PROPERTIES
            DEPENDS generate_samples
            WORKING_DIRECTORY ${CMAKE_BINARY_DIR})

        add_test(NAME cli_inspect_ok_pem
                 COMMAND pkinit_inspect ${GSB_SAMPLE_DIR}/sample_ok.pem
                                        ${GSB_SAMPLE_DIR}/account_admin.txt
                                        --expect-code Ok)
        set_tests_properties(cli_inspect_ok_pem PROPERTIES
            DEPENDS generate_samples
            WORKING_DIRECTORY ${CMAKE_BINARY_DIR})

        # cert_file ; ctest name ; expected VerifyCode
        foreach(scenario
                "sample_esc9_no_sid.der;cli_inspect_esc9;StrongSidExtensionMissing"
                "sample_esc10_sid_mismatch.der;cli_inspect_esc10;SidMismatch"
                "sample_no_clientauth_eku.der;cli_inspect_no_clientauth;MissingClientAuthEku"
                "sample_multi_upn.der;cli_inspect_multi_upn;MultipleUpnConflict"
                "sample_codesigning_only.der;cli_inspect_codesigning;MissingClientAuthEku")
            list(GET scenario 0 cert_file)
            list(GET scenario 1 test_name)
            list(GET scenario 2 expected_code)
            add_test(NAME ${test_name}
                     COMMAND pkinit_inspect ${GSB_SAMPLE_DIR}/${cert_file}
                                            ${GSB_SAMPLE_DIR}/account_admin.txt
                                            --expect-code ${expected_code})
            set_tests_properties(${test_name} PROPERTIES
                DEPENDS generate_samples
                WORKING_DIRECTORY ${CMAKE_BINARY_DIR})
        endforeach()
    endif()
endif()

include(GNUInstallDirs)
install(TARGETS gsb_pkinit
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(DIRECTORY include/gsb DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
