cmake_minimum_required(VERSION 3.16)

# Some macOS sandboxes expose /usr/bin/ar and /usr/bin/ranlib as Xcode
# selector shims even when the standalone Command Line Tools are installed.
# Prefer the real tools shipped with the Command Line Tools.
if(APPLE)
    set(_seqalign_clt_bin "/Library/Developer/CommandLineTools/usr/bin")
    if(EXISTS "${_seqalign_clt_bin}/ar")
        set(CMAKE_AR "${_seqalign_clt_bin}/ar" CACHE FILEPATH
            "Static library archiver" FORCE)
    endif()
    if(EXISTS "${_seqalign_clt_bin}/ranlib")
        set(CMAKE_RANLIB "${_seqalign_clt_bin}/ranlib" CACHE FILEPATH
            "Static library indexer" FORCE)
    endif()
endif()

project(w09_2323c6b96a VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(SEQALIGN_BUILD_TESTS "Build seqalign unit tests" ON)
option(SEQALIGN_BUILD_BENCHMARKS "Build seqalign benchmarks" ON)
option(SEQALIGN_NATIVE_ARCH "Build with -march=native for the current machine" ON)

if(SEQALIGN_NATIVE_ARCH AND CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    add_compile_options(-march=native)
endif()

add_library(seqalign STATIC
    src/sequence_alignment.cpp
)

target_include_directories(seqalign
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(seqalign PRIVATE
        -Wall
        -Wextra
        -Wpedantic
        -Wshadow
    )
endif()

set_target_properties(seqalign PROPERTIES
    POSITION_INDEPENDENT_CODE ON
)

if(SEQALIGN_BUILD_TESTS)
    enable_testing()
    add_executable(seqalign_tests
        tests/test_sequence_alignment.cpp
    )
    target_link_libraries(seqalign_tests PRIVATE seqalign)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(seqalign_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME seqalign_correctness COMMAND seqalign_tests)
endif()

if(SEQALIGN_BUILD_BENCHMARKS)
    add_executable(seqalign_bench
        benchmarks/bench_sequence_alignment.cpp
    )
    target_link_libraries(seqalign_bench PRIVATE seqalign)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(seqalign_bench PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endif()
