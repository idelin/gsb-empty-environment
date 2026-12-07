cmake_minimum_required(VERSION 3.16)

# Robustness for macOS sandboxes where /usr/bin/ar is the xcode-select shim
# but the standalone Command Line Tools provide a working archiver. Prefer an
# explicit user-supplied CMAKE_AR; otherwise use the CLT ar when present.
if(APPLE AND NOT CMAKE_AR AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
        CACHE FILEPATH "Archiver for static libraries" FORCE)
    if(NOT CMAKE_RANLIB AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib")
        set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
            CACHE FILEPATH "Archive indexer" FORCE)
    endif()
endif()

project(nfcsec
    VERSION 1.0.0
    DESCRIPTION "Zero-dependency C++17 NFC-SEC (SSE/SCH) secure channel library"
    LANGUAGES CXX
)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(NFCSEC_BUILD_TESTS "Build the NFC-SEC unit test suite" ON)
option(NFCSEC_BUILD_EXAMPLES "Build the NFC-SEC demo application" ON)

# ---------------------------------------------------------------------------
# Core library: self-contained, no third-party dependencies.
# ---------------------------------------------------------------------------
add_library(nfcsec STATIC
    src/bytes.cpp
    src/sha256.cpp
    src/hmac_sha256.cpp
    src/aes128.cpp
    src/gcm.cpp
    src/pdu.cpp
    src/session.cpp
)

add_library(nfcsec::nfcsec ALIAS nfcsec)

target_include_directories(nfcsec PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)

target_compile_features(nfcsec PUBLIC cxx_std_17)
set_target_properties(nfcsec PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
)

if(MSVC)
    target_compile_options(nfcsec PRIVATE /W4 /permissive-)
else()
    target_compile_options(nfcsec PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
endif()

# ---------------------------------------------------------------------------
# Unit tests (tiny self-contained runner, no test framework dependency).
# ---------------------------------------------------------------------------
if(NFCSEC_BUILD_TESTS)
    enable_testing()

    add_executable(nfcsec_tests
        tests/test_main.cpp
        tests/test_crypto.cpp
        tests/test_pdu.cpp
        tests/test_session.cpp
    )
    target_link_libraries(nfcsec_tests PRIVATE nfcsec)
    if(MSVC)
        target_compile_options(nfcsec_tests PRIVATE /W4)
    else()
        target_compile_options(nfcsec_tests PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
    endif()

    add_test(NAME nfcsec_unit_tests COMMAND nfcsec_tests)

    # Also run the demo as a smoke test (it performs a full handshake plus an
    # attempted replay that must be rejected).
    if(NFCSEC_BUILD_EXAMPLES)
        add_test(NAME nfcsec_demo_smoke COMMAND nfcsec_demo)
    endif()
endif()

# ---------------------------------------------------------------------------
# Demo / example.
# ---------------------------------------------------------------------------
if(NFCSEC_BUILD_EXAMPLES)
    add_executable(nfcsec_demo examples/secure_chat_demo.cpp)
    target_link_libraries(nfcsec_demo PRIVATE nfcsec)
    if(NOT MSVC)
        target_compile_options(nfcsec_demo PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endif()

# ---------------------------------------------------------------------------
# Install rules for embedders.
# ---------------------------------------------------------------------------
include(GNUInstallDirs)
install(TARGETS nfcsec
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
install(DIRECTORY include/nfcsec
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)
