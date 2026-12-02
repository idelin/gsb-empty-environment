cmake_minimum_required(VERSION 3.16)

# Headless macOS sandboxes may have /usr/bin/ar and /usr/bin/ranlib as
# xcode-select shims that fail without an active Xcode selection.  The
# Command Line Tools archiver works directly; prefer it when the user has not
# explicitly chosen an archiver.  On Linux/other platforms this block is inert.
if(APPLE AND NOT DEFINED CMAKE_AR AND NOT DEFINED CMAKE_RANLIB)
    set(_spdmv_clt_bin "/Library/Developer/CommandLineTools/usr/bin")
    if(EXISTS "${_spdmv_clt_bin}/ar" AND EXISTS "${_spdmv_clt_bin}/ranlib")
        set(CMAKE_AR "${_spdmv_clt_bin}/ar" CACHE FILEPATH "Static archiver" FORCE)
        set(CMAKE_RANLIB "${_spdmv_clt_bin}/ranlib" CACHE FILEPATH "Archive indexer" FORCE)
    endif()
endif()

project(spdmv
        VERSION 1.0.0
        LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(SPDMV_BUILD_TESTS "Build spdmv unit test suite" ON)
option(SPDMV_BUILD_EXAMPLES "Build spdmv example handshake demo" ON)

add_library(spdmv STATIC
    src/endian.cpp
    src/sha2.cpp
    src/messages.cpp
    src/capabilities.cpp
    src/algorithms.cpp
    src/transcript.cpp
    src/verifier.cpp
)

target_include_directories(spdmv
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_compile_features(spdmv PUBLIC cxx_std_17)

if(MSVC)
    target_compile_options(spdmv PRIVATE /W4 /permissive-)
else()
    target_compile_options(spdmv PRIVATE
        -Wall -Wextra -Wpedantic -Wshadow
    )
endif()

set_target_properties(spdmv PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    CXX_VISIBILITY_PRESET hidden
)

if(SPDMV_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

if(SPDMV_BUILD_EXAMPLES)
    add_subdirectory(examples)
endif()
