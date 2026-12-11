cmake_minimum_required(VERSION 3.16)

# Some macOS command-line-only installations expose /usr/bin/ar and
# /usr/bin/ranlib as xcode-select shims even though the SDK tools are present.
# Prefer the real tools when they are installed.
if(APPLE AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    if(NOT CMAKE_AR)
        set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
            CACHE FILEPATH "Archiver" FORCE)
    endif()
    if(NOT CMAKE_RANLIB AND
       EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib")
        set(CMAKE_RANLIB
            "/Library/Developer/CommandLineTools/usr/bin/ranlib"
            CACHE FILEPATH "Archive indexer" FORCE)
    endif()
endif()

project(freesurface_intersection LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(FREESURFACE_BUILD_TESTS "Build the regression test executable" ON)

add_library(freesurface
    src/surface.cpp
    src/intersect.cpp
)
add_library(freesurface::freesurface ALIAS freesurface)

target_include_directories(freesurface
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
)

if(MSVC)
    target_compile_options(freesurface PRIVATE /W4 /permissive-)
else()
    target_compile_options(freesurface PRIVATE -Wall -Wextra -Wpedantic)
endif()

if(FREESURFACE_BUILD_TESTS)
    enable_testing()
    add_executable(freesurface_tests tests/test_intersection.cpp)
    target_link_libraries(freesurface_tests PRIVATE freesurface)
    add_test(NAME freesurface_tests COMMAND freesurface_tests)
endif()
