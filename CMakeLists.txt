cmake_minimum_required(VERSION 3.16)
project(w06_3e7f10d4e8 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# In sandboxed macOS environments the /usr/bin/ar and /usr/bin/ranlib shims
# can fail with "xcode-select: No developer tools were found" even though the
# standalone Command Line Tools toolchain is installed. Prefer the real CLT
# archive tools when present; on normal systems this path does not exist and
# CMake keeps its default tool detection.
if(APPLE)
    set(_WMBUS_CLT_BIN "/Library/Developer/CommandLineTools/usr/bin")
    if(EXISTS "${_WMBUS_CLT_BIN}/ar")
        set(CMAKE_AR "${_WMBUS_CLT_BIN}/ar" CACHE FILEPATH "Static archiver" FORCE)
        if(EXISTS "${_WMBUS_CLT_BIN}/ranlib")
            set(CMAKE_RANLIB "${_WMBUS_CLT_BIN}/ranlib" CACHE FILEPATH "Archive indexer" FORCE)
        endif()
    endif()
    unset(_WMBUS_CLT_BIN)
endif()

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(WMBUS_BUILD_TESTS "Build self-contained unit tests" ON)
option(WMBUS_BUILD_DEMO  "Build wmbus_demo command line example" ON)

add_library(wmbus_secure STATIC
    src/types.cpp
    src/aes128.cpp
    src/cmac.cpp
    src/oms.cpp
    src/frame.cpp
    src/replay.cpp
    src/reassembly.cpp
    src/engine.cpp
)
target_include_directories(wmbus_secure PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)
target_compile_features(wmbus_secure PUBLIC cxx_std_17)
target_compile_options(wmbus_secure PRIVATE
    -Wall -Wextra -Wpedantic
)

if(WMBUS_BUILD_TESTS)
    enable_testing()
    add_executable(wmbus_tests tests/test_wmbus.cpp)
    target_link_libraries(wmbus_tests PRIVATE wmbus_secure)
    target_compile_options(wmbus_tests PRIVATE -Wall -Wextra -Wpedantic)
    add_test(NAME wmbus_tests COMMAND wmbus_tests)
endif()

if(WMBUS_BUILD_DEMO)
    add_executable(wmbus_demo examples/wmbus_demo.cpp)
    target_link_libraries(wmbus_demo PRIVATE wmbus_secure)
    target_compile_options(wmbus_demo PRIVATE -Wall -Wextra -Wpedantic)
    add_test(NAME wmbus_demo_smoke COMMAND wmbus_demo --selftest)
endif()
