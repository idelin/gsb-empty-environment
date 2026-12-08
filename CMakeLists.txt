cmake_minimum_required(VERSION 3.16)
project(w09_1da7a7682d CXX)

# gsb k-way ordered-stream merge component - pure C++20 standard library.
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(GSB_BUILD_TESTS "Build the correctness test suite" ON)
option(GSB_BUILD_BENCH "Build the throughput benchmark" ON)
option(GSB_BUILD_TOOLS "Build the kway-merge CLI" ON)
option(GSB_NATIVE_ARCH "Tune the benchmark for the host CPU (-march=native)" ON)

if(CMAKE_BUILD_TYPE STREQUAL "Release")
    add_compile_options(-O3)
endif()

# Header-only embeddable component: target `gsb::kway`.
add_library(gsb_kway INTERFACE)
add_library(gsb::kway ALIAS gsb_kway)
target_include_directories(gsb_kway INTERFACE
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
    "$<INSTALL_INTERFACE:include>")
target_compile_features(gsb_kway INTERFACE cxx_std_20)

add_library(gsb_warnings INTERFACE)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(gsb_warnings INTERFACE
        -Wall -Wextra -Wpedantic)
endif()

enable_testing()

if(GSB_BUILD_TESTS)
    add_executable(test_kway tests/test_kway.cpp)
    target_link_libraries(test_kway PRIVATE gsb_kway gsb_warnings)
    add_test(NAME kway_correctness COMMAND test_kway)
    set_tests_properties(kway_correctness PROPERTIES
        WORKING_DIRECTORY "${CMAKE_BINARY_DIR}")
endif()

if(GSB_BUILD_BENCH)
    add_executable(gsb_bench bench/bench_kway.cpp)
    target_link_libraries(gsb_bench PRIVATE gsb_kway gsb_warnings)
    if(GSB_NATIVE_ARCH AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(gsb_bench PRIVATE -march=native)
    endif()
endif()

if(GSB_BUILD_TOOLS)
    add_executable(kway_merge tools/kway_merge_cli.cpp)
    target_link_libraries(kway_merge PRIVATE gsb_kway gsb_warnings)
endif()
