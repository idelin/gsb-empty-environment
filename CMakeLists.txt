cmake_minimum_required(VERSION 3.16)
project(w03_982e41f098 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# macOS compatibility: when only the Command Line Tools are installed and
# `xcode-select` has no active developer directory, the /usr/bin/ar and
# /usr/bin/ranlib shims fail with an xcode-select error. Prefer the real
# archive tools shipped with the Command Line Tools in that case.
if(APPLE)
    find_program(PIVGUARD_CLT_AR NAMES ar
                 PATHS /Library/Developer/CommandLineTools/usr/bin
                 NO_DEFAULT_PATH)
    if(PIVGUARD_CLT_AR AND NOT CMAKE_AR MATCHES "CommandLineTools")
        set(CMAKE_AR "${PIVGUARD_CLT_AR}" CACHE FILEPATH "Static archive tool" FORCE)
        find_program(PIVGUARD_CLT_RANLIB NAMES ranlib
                     PATHS /Library/Developer/CommandLineTools/usr/bin
                     NO_DEFAULT_PATH)
        if(PIVGUARD_CLT_RANLIB)
            set(CMAKE_RANLIB "${PIVGUARD_CLT_RANLIB}" CACHE FILEPATH "Archive index tool" FORCE)
        endif()
    endif()
endif()

# ---------------------------------------------------------------------------
# pivguard: embeddable static library. Standard C++17 only; no third-party
# dependencies. Cryptography is injected by the caller via callbacks.
# ---------------------------------------------------------------------------
add_library(pivguard STATIC
    src/result.cpp
    src/ber_tlv.cpp
    src/fascn.cpp
    src/chuid.cpp
    src/piv_policy.cpp
    src/apdu.cpp
    src/piv_session.cpp
)

add_library(PivGuard::pivguard ALIAS pivguard)

target_include_directories(pivguard PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)

set_target_properties(pivguard PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(pivguard PRIVATE
        -Wall -Wextra -Wpedantic -Wshadow -Wconversion
    )
endif()

# ---------------------------------------------------------------------------
# Zero-external-dependency unit tests (custom minimal harness).
# ---------------------------------------------------------------------------
option(PIVGUARD_BUILD_TESTS "Build pivguard unit tests" ON)

if(PIVGUARD_BUILD_TESTS)
    enable_testing()

    add_executable(pivguard_tests
        tests/test_main.cpp
        tests/test_ber_tlv.cpp
        tests/test_fascn_chuid.cpp
        tests/test_session.cpp
    )

    target_link_libraries(pivguard_tests PRIVATE pivguard)

    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(pivguard_tests PRIVATE
            -Wall -Wextra -Wpedantic -Wshadow -Wconversion
        )
    endif()

    add_test(NAME pivguard_unit_tests
             COMMAND pivguard_tests)
endif()

# ---------------------------------------------------------------------------
# Install rules for embedders (optional; the static target can also be added
# directly via add_subdirectory).
# ---------------------------------------------------------------------------
include(GNUInstallDirs)
install(TARGETS pivguard
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
        LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/include/pivguard
        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
