cmake_minimum_required(VERSION 3.16)
project(w03_452775b671 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Some macOS images expose /usr/bin/ar as an xcode-select shim even though the
# standalone Command Line Tools ship a working archiver at the fixed CLT path
# and xcode-select has no active developer directory.  Compiler detection can
# pin CMAKE_AR to the shim; override the directory-scope variable after
# project() so generated archive rules use the real tool.  On other platforms
# (or when CLT is absent) CMake's normal PATH lookup is retained.
if(APPLE AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
  set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar")
  set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib")
endif()

option(TRILLSEC_BUILD_TESTS "Build the offline unit test suite" ON)
option(TRILLSEC_BUILD_TOOLS "Build the trill_check single-frame CLI" ON)

# The library is required to compile cleanly with the exact strict warning
# contract of the task: -std=c++17 -Wall -Wextra -Wconversion -Werror.
set(TRILLSEC_STRICT_FLAGS
    -std=c++17
    -Wall
    -Wextra
    -Wconversion
    -Werror)

add_library(trillsec STATIC
    src/error.cpp
    src/types.cpp
    src/mac_address.cpp
    src/frame_decoder.cpp
    src/frame_verifier.cpp)

target_include_directories(trillsec PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>)
target_compile_options(trillsec PRIVATE ${TRILLSEC_STRICT_FLAGS})

if(TRILLSEC_BUILD_TESTS)
    enable_testing()
    add_executable(trill_tests tests/trill_tests.cpp)
    target_link_libraries(trill_tests PRIVATE trillsec)
    target_compile_options(trill_tests PRIVATE ${TRILLSEC_STRICT_FLAGS})
    add_test(NAME trill_security_unit_tests
             COMMAND trill_tests)
    set_tests_properties(trill_security_unit_tests PROPERTIES
        WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
endif()

if(TRILLSEC_BUILD_TOOLS)
    add_executable(trill_check tools/trill_check.cpp)
    target_link_libraries(trill_check PRIVATE trillsec)
    target_compile_options(trill_check PRIVATE ${TRILLSEC_STRICT_FLAGS})
endif()
