cmake_minimum_required(VERSION 3.16)

# macOS sandbox compatibility: the /usr/bin clang/ar/ranlib shims can fail
# when xcode-select has no active developer directory. When the real Command
# Line Tools are present, put their binaries first on PATH and pin the
# archiver/compiler before project() runs binary detection.
if(APPLE AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(ENV{PATH} "/Library/Developer/CommandLineTools/usr/bin:$ENV{PATH}")
    if(NOT CMAKE_AR)
        set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
            CACHE FILEPATH "Archive tool" FORCE)
    endif()
    if(NOT CMAKE_RANLIB)
        set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
            CACHE FILEPATH "Ranlib tool" FORCE)
    endif()
    if(NOT CMAKE_CXX_COMPILER AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/clang++")
        set(CMAKE_CXX_COMPILER "/Library/Developer/CommandLineTools/usr/bin/clang++"
            CACHE FILEPATH "CXX compiler" FORCE)
    endif()
endif()

project(mioty_ts_unb_security VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(mioty_core STATIC
    src/common.cpp
    src/aes128.cpp
    src/cmac.cpp
    src/ctr.cpp
    src/frame.cpp
    src/fragment.cpp
    src/replay_window.cpp
    src/reassembly.cpp
    src/session.cpp
    src/secure_link.cpp
)
target_include_directories(mioty_core PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)
target_compile_options(mioty_core PRIVATE -Wall -Wextra -Wpedantic)

option(MIOTY_BUILD_TESTS "Build MIOTY component tests" ON)
if(MIOTY_BUILD_TESTS)
    enable_testing()

    add_executable(mioty_tests
        tests/test_main.cpp
        tests/test_aes.cpp
        tests/test_cmac.cpp
        tests/test_ctr.cpp
        tests/test_frame.cpp
        tests/test_reassembly.cpp
        tests/test_session.cpp
        tests/test_overflow.cpp
        tests/test_reflection.cpp
        tests/test_e2e.cpp
    )
    target_link_libraries(mioty_tests PRIVATE mioty_core)
    target_compile_options(mioty_tests PRIVATE -Wall -Wextra -Wpedantic)

    add_test(NAME mioty_unit COMMAND mioty_tests)
    add_test(NAME mioty_crypto COMMAND mioty_tests crypto)
    add_test(NAME mioty_reassembly COMMAND mioty_tests reassembly)
    add_test(NAME mioty_session COMMAND mioty_tests session)
    add_test(NAME mioty_overflow COMMAND mioty_tests overflow)
    add_test(NAME mioty_reflection COMMAND mioty_tests reflection)
    add_test(NAME mioty_e2e COMMAND mioty_tests e2e)
endif()

option(MIOTY_BUILD_EXAMPLES "Build MIOTY demo" ON)
if(MIOTY_BUILD_EXAMPLES)
    add_executable(mioty_demo examples/demo.cpp)
    target_link_libraries(mioty_demo PRIVATE mioty_core)
    target_compile_options(mioty_demo PRIVATE -Wall -Wextra -Wpedantic)
endif()
