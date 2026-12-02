cmake_minimum_required(VERSION 3.16)
project(w03_42da95519c CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# macOS image quirk: /usr/bin/ar and /usr/bin/ranlib may be xcode-select
# shims that fail without a configured developer directory. Compiler
# detection records the PATH-resolved shim in CMAKE_AR; redirect the archive
# tools to the real Command Line Tools binaries when they are present.
if(APPLE AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar")
    if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib")
        set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib")
    endif()
endif()

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(SECOC_BUILD_TESTS "Build SecOC unit test executable" ON)
option(SECOC_BUILD_EXAMPLES "Build SecOC end-to-end demo" ON)

add_library(secoc STATIC
    src/config.cpp
    src/freshness.cpp
    src/frame_codec.cpp
    src/receiver.cpp
)

target_include_directories(secoc PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(secoc PRIVATE -Wall -Wextra -Wpedantic)
endif()

set_target_properties(secoc PROPERTIES POSITION_INDEPENDENT_CODE ON)

if(SECOC_BUILD_TESTS)
    enable_testing()
    add_executable(secoc_tests tests/secoc_test.cpp)
    target_link_libraries(secoc_tests PRIVATE secoc)
    target_compile_definitions(secoc_tests PRIVATE
        SECOC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(secoc_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME secoc_unit_tests COMMAND secoc_tests)
endif()

if(SECOC_BUILD_EXAMPLES)
    add_executable(secoc_demo examples/secoc_demo.cpp)
    target_link_libraries(secoc_demo PRIVATE secoc)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(secoc_demo PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME secoc_demo
        COMMAND secoc_demo ${CMAKE_CURRENT_SOURCE_DIR}/config/secoc_example.conf
        WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
endif()
