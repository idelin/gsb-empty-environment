cmake_minimum_required(VERSION 3.16)
project(dmrpsync CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# Environment portability shim: on Command-Line-Tools-only macOS images the
# /usr/bin/ar and /usr/bin/ranlib binaries are xcode-select dispatch stubs
# that fail when the active developer directory is missing. When CMake picked
# those stubs and the real tools exist in the Command Line Tools tree, use
# the real archivers directly. On a normal toolchain the guard is inert.
if(APPLE)
    set(_DMR_CLT_BIN "/Library/Developer/CommandLineTools/usr/bin")
    if(CMAKE_AR STREQUAL "/usr/bin/ar" AND EXISTS "${_DMR_CLT_BIN}/ar")
        set(CMAKE_AR "${_DMR_CLT_BIN}/ar" CACHE FILEPATH "Archiver" FORCE)
    endif()
    if(CMAKE_RANLIB STREQUAL "/usr/bin/ranlib" AND
       EXISTS "${_DMR_CLT_BIN}/ranlib")
        set(CMAKE_RANLIB "${_DMR_CLT_BIN}/ranlib" CACHE FILEPATH "Ranlib" FORCE)
    endif()
endif()

option(DMRPSYNC_BUILD_TESTS "Build the dmrpsync CTest suite" ON)
option(DMRPSYNC_BUILD_DEMO  "Build the dmr_sync_demo walk-through" ON)

add_library(dmrpsync STATIC
    src/common.cpp
    src/crc16.cpp
    src/aes256_ofb.cpp
    src/lfsr32.cpp
    src/key_registry.cpp
    src/pi_header.cpp
    src/emb_fragment.cpp
    src/mi_reassembler.cpp
    src/superframe.cpp)

target_include_directories(dmrpsync PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
    target_compile_options(dmrpsync PRIVATE -Wall -Wextra -Wpedantic)
    if(DMRPSYNC_ENABLE_SANITIZERS)
        target_compile_options(dmrpsync PUBLIC -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(dmrpsync PUBLIC -fsanitize=address,undefined)
    endif()
endif()

enable_testing()

if(DMRPSYNC_BUILD_TESTS)
    add_executable(dmrpsync_tests tests/test_dmrpsync.cpp)
    target_link_libraries(dmrpsync_tests PRIVATE dmrpsync)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
        target_compile_options(dmrpsync_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME unit_tests COMMAND dmrpsync_tests)
endif()

if(DMRPSYNC_BUILD_DEMO)
    add_executable(dmr_sync_demo examples/dmr_sync_demo.cpp)
    target_link_libraries(dmr_sync_demo PRIVATE dmrpsync)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
        target_compile_options(dmr_sync_demo PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME demo_smoke COMMAND dmr_sync_demo)
endif()
