cmake_minimum_required(VERSION 3.16)

# Some macOS command-line-tool installations leave /usr/bin/ar routed
# through a broken xcrun shim. Prefer the real tool when it is available.
if(APPLE AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_AR
        "/Library/Developer/CommandLineTools/usr/bin/ar"
        CACHE FILEPATH "Archiver" FORCE)
    set(CMAKE_RANLIB
        "/Library/Developer/CommandLineTools/usr/bin/ranlib"
        CACHE FILEPATH "Ranlib" FORCE)
endif()

project(w07_701da9ff31 CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(APPLE AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_CXX_COMPILER_AR
        "/Library/Developer/CommandLineTools/usr/bin/ar"
        CACHE FILEPATH "C++ archiver" FORCE)
    set(CMAKE_CXX_COMPILER_RANLIB
        "/Library/Developer/CommandLineTools/usr/bin/ranlib"
        CACHE FILEPATH "C++ ranlib" FORCE)
endif()

add_library(segment_engine
    src/segment_engine.cpp
)
add_library(unisys2200::segment_engine ALIAS segment_engine)

target_include_directories(segment_engine
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_features(segment_engine PUBLIC cxx_std_17)

if(MSVC)
    target_compile_options(segment_engine PRIVATE /W4 /permissive-)
else()
    target_compile_options(segment_engine PRIVATE -Wall -Wextra -Wpedantic)
endif()

option(SEGMENT_ENGINE_BUILD_TESTS "Build segment engine tests" ON)

if(SEGMENT_ENGINE_BUILD_TESTS)
    enable_testing()

    add_executable(segment_engine_tests
        tests/segment_engine_tests.cpp
    )
    target_link_libraries(segment_engine_tests PRIVATE segment_engine)
    add_test(NAME segment_engine_tests COMMAND segment_engine_tests)
endif()
