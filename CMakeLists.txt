cmake_minimum_required(VERSION 3.16)
project(w05_535f56db6a CXX)

# In sandboxed/headless macOS environments the /usr/bin/ar and /usr/bin/ranlib
# xcode shims can fail because no active Xcode/developer directory is selectable.
# Force the real Command Line Tools archiver when it is present; on a normal
# developer machine this path is the same toolchain and the result is identical
# to CMake's default discovery.
if(APPLE AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar" CACHE FILEPATH "Static archive archiver" FORCE)
    if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib")
        set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib" CACHE FILEPATH "Static archive indexer" FORCE)
    endif()
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(ISA100_BUILD_TESTS "Build ISA100.11a engine unit tests" ON)
option(ISA100_BUILD_EXAMPLES "Build ISA100.11a gateway demo" ON)

add_library(isa100_security STATIC
    src/aes128.cpp
    src/ccm_star.cpp
    src/nonce.cpp
    src/security_header.cpp
    src/keys.cpp
    src/replay_window.cpp
    src/wire_codec.cpp
    src/frame_engine.cpp
)

add_library(isa100::security ALIAS isa100_security)

target_include_directories(isa100_security PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include)

target_compile_options(isa100_security PRIVATE
    -Wall -Wextra -Wpedantic)

if(ISA100_BUILD_TESTS)
    enable_testing()

    add_executable(isa100_tests
        tests/test_main.cpp
        tests/test_aes.cpp
        tests/test_ccm.cpp
        tests/test_nonce.cpp
        tests/test_security_header.cpp
        tests/test_keys.cpp
        tests/test_replay.cpp
        tests/test_wire_engine.cpp
    )

    target_link_libraries(isa100_tests PRIVATE isa100::security)
    target_compile_options(isa100_tests PRIVATE
        -Wall -Wextra -Wpedantic)

    add_test(NAME isa100_unit_tests COMMAND isa100_tests)
endif()

if(ISA100_BUILD_EXAMPLES)
    add_executable(isa100_demo examples/gateway_demo.cpp)
    target_link_libraries(isa100_demo PRIVATE isa100::security)
    target_compile_options(isa100_demo PRIVATE
        -Wall -Wextra -Wpedantic)
    add_test(NAME isa100_gateway_demo COMMAND isa100_demo)
endif()
