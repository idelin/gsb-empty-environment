cmake_minimum_required(VERSION 3.16)
project(w04_2f9d42b70a CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Prefer a real toolchain archiver: on macOS /usr/bin/ar may be an
# xcode-select shim that fails when no active developer directory is set.
find_program(AFDX_AR_EXECUTABLE NAMES ar
    HINTS "/Library/Developer/CommandLineTools/usr/bin")
if(AFDX_AR_EXECUTABLE)
    set(CMAKE_AR "${AFDX_AR_EXECUTABLE}" CACHE FILEPATH "Archiver executable" FORCE)
endif()
find_program(AFDX_RANLIB_EXECUTABLE NAMES ranlib
    HINTS "/Library/Developer/CommandLineTools/usr/bin")
if(AFDX_RANLIB_EXECUTABLE)
    set(CMAKE_RANLIB "${AFDX_RANLIB_EXECUTABLE}" CACHE FILEPATH "Ranlib executable" FORCE)
endif()

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(AFDX_GUARD_BUILD_TESTS "Build afdx_guard unit tests" ON)
option(AFDX_GUARD_BUILD_EXAMPLES "Build afdx_guard example" ON)

add_library(afdx_guard STATIC
    src/afdx_guard.cpp
)
target_include_directories(afdx_guard PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
set_target_properties(afdx_guard PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(afdx_guard PRIVATE -Wall -Wextra -Wpedantic)
endif()

if(AFDX_GUARD_BUILD_TESTS)
    enable_testing()
    add_executable(afdx_tests tests/test_afdx_guard.cpp)
    target_link_libraries(afdx_tests PRIVATE afdx_guard)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(afdx_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME afdx_unit_tests COMMAND afdx_tests)
endif()

if(AFDX_GUARD_BUILD_EXAMPLES)
    add_executable(afdx_demo examples/quickstart.cpp)
    target_link_libraries(afdx_demo PRIVATE afdx_guard)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(afdx_demo PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endif()
