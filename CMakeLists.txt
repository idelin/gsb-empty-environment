cmake_minimum_required(VERSION 3.16)
project(w09_542904bf8e CXX)

# Some headless macOS toolchains expose an /usr/bin/ar xcrun shim even though
# the CommandLineTools archive tools are installed directly.  Prefer the real
# tool when CMake's compiler probe selected the shim.
if (APPLE AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
        CACHE FILEPATH "archiver" FORCE)
    set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
        CACHE FILEPATH "archive indexer" FORCE)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if (NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "build type" FORCE)
endif()

add_library(npy_stream STATIC
    src/npy_stream.cpp
)
add_library(npy_stream::npy_stream ALIAS npy_stream)
add_library(npy::npy ALIAS npy_stream)

target_include_directories(npy_stream
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
        $<INSTALL_INTERFACE:include>
)

if (MSVC)
    target_compile_options(npy_stream PRIVATE /W4 /permissive-)
else()
    target_compile_options(npy_stream PRIVATE -Wall -Wextra -Wpedantic)
endif()

include(CTest)
if (BUILD_TESTING)
    add_executable(npy_stream_tests
        tests/npy_stream_tests.cpp
    )
    target_link_libraries(npy_stream_tests PRIVATE npy_stream::npy_stream)
    add_test(NAME npy_stream_tests COMMAND npy_stream_tests)

    add_executable(npy_stream_bench
        tools/npy_stream_bench.cpp
    )
    target_link_libraries(npy_stream_bench PRIVATE npy_stream::npy_stream)
endif()
