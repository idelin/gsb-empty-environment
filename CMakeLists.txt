cmake_minimum_required(VERSION 3.16)

# Robustness for minimal macOS Command Line Tools environments: when the active
# developer directory is unset, /usr/bin/ar and /usr/bin/ranlib are
# xcode-select shims that fail. The real binutils live next to clang under the
# CLT prefix. Prefer them when present; on every other platform this is a no-op.
if(APPLE)
    if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
        set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
            CACHE FILEPATH "Archiver" FORCE)
    endif()
    if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib")
        set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
            CACHE FILEPATH "Ranlib" FORCE)
    endif()
endif()

project(xz_audit
    VERSION 1.0.0
    DESCRIPTION "Embeddable C++17 pre-decompression auditor for .xz containers"
    LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(XZ_AUDIT_BUILD_TESTS "Build the xz_audit unit tests" ON)
option(XZ_AUDIT_BUILD_CLI "Build the xz-audit command line tool" ON)
option(XZ_AUDIT_SANITIZE "Build tests with AddressSanitizer + UndefinedBehaviorSanitizer" OFF)

# ---------------------------------------------------------------------------
# Static library: pure C++17 standard library, no external dependencies.
# ---------------------------------------------------------------------------
add_library(xz_audit STATIC
    src/crc.cpp
    src/vli.cpp
    src/lzma2.cpp
    src/xz_audit.cpp)

add_library(xz_audit::xz_audit ALIAS xz_audit)

target_include_directories(xz_audit
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src)

if(MSVC)
    target_compile_options(xz_audit PRIVATE /W4 /permissive-)
else()
    target_compile_options(xz_audit PRIVATE -Wall -Wextra -Wpedantic -Wshadow
                                            -Wconversion -Wsign-conversion)
endif()

if(XZ_AUDIT_SANITIZE)
    target_compile_options(xz_audit PRIVATE -fsanitize=address,undefined
                                            -fno-omit-frame-pointer)
    target_link_options(xz_audit PRIVATE -fsanitize=address,undefined)
endif()

# ---------------------------------------------------------------------------
# Command line auditor (small embedding/example front-end).
# ---------------------------------------------------------------------------
if(XZ_AUDIT_BUILD_CLI)
    add_executable(xz-audit apps/xz_audit_cli.cpp)
    target_link_libraries(xz-audit PRIVATE xz_audit)
    if(MSVC)
        target_compile_options(xz-audit PRIVATE /W4)
    else()
        target_compile_options(xz-audit PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    if(XZ_AUDIT_SANITIZE)
        target_compile_options(xz-audit PRIVATE -fsanitize=address,undefined
                                                -fno-omit-frame-pointer)
        target_link_options(xz-audit PRIVATE -fsanitize=address,undefined)
    endif()
endif()

# ---------------------------------------------------------------------------
# Unit tests.
# ---------------------------------------------------------------------------
if(XZ_AUDIT_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

# ---------------------------------------------------------------------------
# Install rules (embeddable usage: install then link against xz_audit).
# ---------------------------------------------------------------------------
include(GNUInstallDirs)
install(TARGETS xz_audit
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
install(DIRECTORY include/xz_audit
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
