cmake_minimum_required(VERSION 3.16)

# On some macOS Command Line Tools setups the /usr/bin/ar and /usr/bin/ranlib
# shims fail because no active developer directory is configured (xcode-select
# error).  Prefer the real CLT binaries when present.  This only affects Apple
# hosts and leaves other platforms on CMake's normal tool detection.
if(APPLE)
    set(_bacnet_clt_ar "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(_bacnet_clt_ranlib "/Library/Developer/CommandLineTools/usr/bin/ranlib")
    if(EXISTS "${_bacnet_clt_ar}")
        set(CMAKE_AR "${_bacnet_clt_ar}" CACHE FILEPATH "Static archiver" FORCE)
    endif()
    if(EXISTS "${_bacnet_clt_ranlib}")
        set(CMAKE_RANLIB "${_bacnet_clt_ranlib}" CACHE FILEPATH "Archive indexer" FORCE)
    endif()
endif()

project(bacnet_clause24 CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(BACNET_CLAUSE24_BUILD_TESTS "Build Clause 24 unit tests" ON)
option(BACNET_CLAUSE24_BUILD_EXAMPLES "Build Clause 24 examples" ON)

add_library(bacnet_clause24 STATIC
    src/sha256.cpp
    src/hmac.cpp
    src/aes128.cpp
    src/frame_codec.cpp
    src/replay.cpp
    src/key_ring.cpp
    src/engine.cpp
)
add_library(bacnet::clause24 ALIAS bacnet_clause24)

target_include_directories(bacnet_clause24 PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(bacnet_clause24 PRIVATE
        -Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion
    )
elseif(MSVC)
    target_compile_options(bacnet_clause24 PRIVATE /W4 /permissive-)
endif()

if(BACNET_CLAUSE24_BUILD_TESTS)
    enable_testing()
    add_executable(bacnet_clause24_tests
        tests/main.cpp
        tests/test_crypto.cpp
        tests/test_codec.cpp
        tests/test_replay.cpp
        tests/test_keyring.cpp
        tests/test_engine.cpp
    )
    target_link_libraries(bacnet_clause24_tests PRIVATE bacnet::clause24)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(bacnet_clause24_tests PRIVATE
            -Wall -Wextra -Wpedantic
        )
    endif()
    add_test(NAME clause24_unit_tests
             COMMAND bacnet_clause24_tests)
endif()

if(BACNET_CLAUSE24_BUILD_EXAMPLES)
    add_executable(clause24_demo examples/demo.cpp)
    target_link_libraries(clause24_demo PRIVATE bacnet::clause24)
endif()
