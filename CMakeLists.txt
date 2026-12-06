cmake_minimum_required(VERSION 3.16)
project(cbfs_audit LANGUAGES CXX)

# On macOS with only the Command Line Tools installed (or when the active
# xcode-select path points at a missing Xcode.app), /usr/bin/ar and
# /usr/bin/ranlib are xcode-select shims that fail without a GUI session.
# Prefer the real CLT archiver binaries when they are available.
if(APPLE)
    if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar" AND
       EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib")
        set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
            CACHE FILEPATH "Static library archiver" FORCE)
        set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
            CACHE FILEPATH "Static library ranlib" FORCE)
    endif()
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build configuration" FORCE)
endif()

option(CBFS_AUDIT_BUILD_TESTS "Build the CBFS auditor unit tests" ON)
option(CBFS_AUDIT_BUILD_TOOLS "Build the cbfs-audit CLI and sample generator" ON)
option(CBFS_AUDIT_BUILD_EXAMPLES "Build the library embedding example" ON)

add_library(cbfs_audit STATIC
    src/cbfs_auditor.cpp
    src/cbfs_audit.cpp
)
add_library(cbfs::audit ALIAS cbfs_audit)

target_include_directories(cbfs_audit PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_features(cbfs_audit PUBLIC cxx_std_17)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(cbfs_audit PRIVATE
        -Wall -Wextra -Wpedantic -Wshadow -Wno-unused-parameter
    )
endif()

if(CBFS_AUDIT_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

if(CBFS_AUDIT_BUILD_TOOLS)
    add_subdirectory(tools)
endif()

if(CBFS_AUDIT_BUILD_EXAMPLES)
    add_subdirectory(examples)
endif()
