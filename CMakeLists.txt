cmake_minimum_required(VERSION 3.16)
project(w06_acb6972a28 CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# macOS workaround: /usr/bin/ar and /usr/bin/ranlib are xcode-select shims that
# fail when no active developer directory is configured. The clang driver
# reports the real archiver next to the Command Line Tools toolchain; prefer
# it when it exists. On normal toolchains this resolves to the same ar.
if(APPLE)
    execute_process(
        COMMAND ${CMAKE_CXX_COMPILER} -print-prog-name=ar
        OUTPUT_VARIABLE TESLA_COMPILER_AR
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET)
    if(TESLA_COMPILER_AR AND EXISTS "${TESLA_COMPILER_AR}")
        set(CMAKE_AR "${TESLA_COMPILER_AR}" CACHE FILEPATH "Archiver" FORCE)
    endif()
    execute_process(
        COMMAND ${CMAKE_CXX_COMPILER} -print-prog-name=ranlib
        OUTPUT_VARIABLE TESLA_COMPILER_RANLIB
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET)
    if(TESLA_COMPILER_RANLIB AND EXISTS "${TESLA_COMPILER_RANLIB}")
        set(CMAKE_RANLIB "${TESLA_COMPILER_RANLIB}" CACHE FILEPATH "Ranlib" FORCE)
    endif()
endif()

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(tesla STATIC
    src/sha256.cpp
    src/tesla.cpp
)
target_include_directories(tesla PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(tesla PRIVATE -Wall -Wextra -Wpedantic)
endif()

enable_testing()

add_executable(tesla_tests tests/test_tesla.cpp)
target_link_libraries(tesla_tests PRIVATE tesla)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(tesla_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_test(NAME tesla_unit_tests COMMAND tesla_tests)

add_executable(tesla_demo examples/demo.cpp)
target_link_libraries(tesla_demo PRIVATE tesla)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(tesla_demo PRIVATE -Wall -Wextra -Wpedantic)
endif()
