cmake_minimum_required(VERSION 3.16)
project(w10b3_3c5f3d469f CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Some command-line-tools-only macOS installations expose a working clang++
# through a wrapper while /usr/bin/ar still tries to trigger xcode-select.
# Prefer the real tools when they are installed at the standard location.
if(APPLE AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
        CACHE FILEPATH "archiver" FORCE)
    set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
        CACHE FILEPATH "ranlib" FORCE)
    set(CMAKE_CXX_ARCHIVE_CREATE
        "/Library/Developer/CommandLineTools/usr/bin/ar qc <TARGET> <OBJECTS>")
    set(CMAKE_CXX_ARCHIVE_APPEND
        "/Library/Developer/CommandLineTools/usr/bin/ar r <TARGET> <OBJECTS>")
    set(CMAKE_CXX_ARCHIVE_FINISH
        "/Library/Developer/CommandLineTools/usr/bin/ranlib <TARGET>")
endif()

option(APER_BUILD_TESTS "Build the ALIGNED PER library tests" ON)
option(APER_BUILD_BENCH "Build the throughput benchmark" ON)

add_library(aper
    src/aper.cpp
    src/encoder.cpp
)
add_library(aper::aper ALIAS aper)

target_include_directories(aper
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)
target_compile_features(aper PUBLIC cxx_std_17)

if(APER_BUILD_TESTS)
    enable_testing()
    add_executable(aper_tests tests/test_aper.cpp)
    target_link_libraries(aper_tests PRIVATE aper)
    add_test(NAME aper_tests COMMAND aper_tests)
endif()

if(APER_BUILD_BENCH)
    add_executable(aper_bench bench/bench_aper.cpp)
    target_link_libraries(aper_bench PRIVATE aper)
endif()
