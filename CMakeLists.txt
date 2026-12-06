cmake_minimum_required(VERSION 3.16)
project(ptp_prong_a CXX)

# Some macOS sandboxes have no active xcode-select developer directory, so the
# /usr/bin/ar and /usr/bin/ranlib shims fail even when Command Line Tools exist.
# Prefer the concrete toolchain archive tools when they are installed.
if(APPLE)
    set(_ptp_clt_ar "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(_ptp_clt_ranlib "/Library/Developer/CommandLineTools/usr/bin/ranlib")
    if(EXISTS "${_ptp_clt_ar}")
        set(CMAKE_AR "${_ptp_clt_ar}" CACHE FILEPATH "Archive tool" FORCE)
    endif()
    if(EXISTS "${_ptp_clt_ranlib}")
        set(CMAKE_RANLIB "${_ptp_clt_ranlib}" CACHE FILEPATH "Ranlib tool" FORCE)
    endif()
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(ptp_security STATIC
    src/byte_io.cpp
    src/sha256.cpp
    src/aes_gmac.cpp
    src/status.cpp
    src/ptp_types.cpp
    src/sequence_window.cpp
    src/ptp_builder.cpp
    src/ptp_parser.cpp
    src/key_store.cpp
    src/verifier.cpp
)

target_include_directories(ptp_security PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(ptp_security PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
elseif(MSVC)
    target_compile_options(ptp_security PRIVATE /W4 /permissive-)
endif()

option(PTP_SECURITY_BUILD_TESTS "Build PTP Prong A unit tests" ON)
if(PTP_SECURITY_BUILD_TESTS)
    enable_testing()

    add_executable(ptp_security_tests
        tests/test_ptp_security.cpp
    )
    target_link_libraries(ptp_security_tests PRIVATE ptp_security)

    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(ptp_security_tests PRIVATE -Wall -Wextra -Wpedantic -Wshadow
        -Wno-missing-field-initializers)
    elseif(MSVC)
        target_compile_options(ptp_security_tests PRIVATE /W4 /permissive-)
    endif()

    add_test(NAME ptp_prong_a_unit_tests COMMAND ptp_security_tests)
endif()

option(PTP_SECURITY_BUILD_EXAMPLES "Build a small end-to-end example" ON)
if(PTP_SECURITY_BUILD_EXAMPLES)
    add_executable(ptp_prong_a_demo examples/basic_verify.cpp)
    target_link_libraries(ptp_prong_a_demo PRIVATE ptp_security)
endif()
