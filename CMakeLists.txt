cmake_minimum_required(VERSION 3.20)
project(weighted_matching VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(weighted_matching STATIC src/weighted_matching.cpp)
add_library(wgm::weighted_matching ALIAS weighted_matching)
target_include_directories(weighted_matching PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>)
target_compile_features(weighted_matching PUBLIC cxx_std_20)
if (MSVC)
    target_compile_options(weighted_matching PRIVATE /W4 /permissive-)
else()
    target_compile_options(weighted_matching PRIVATE -Wall -Wextra -Wpedantic)
endif()

option(WGM_BUILD_TESTS "Build the standalone test suite" ON)
if (WGM_BUILD_TESTS)
    enable_testing()
    add_executable(wgm_tests tests/wgm_tests.cpp)
    target_link_libraries(wgm_tests PRIVATE weighted_matching)
    add_test(NAME wgm_tests COMMAND wgm_tests)
endif()
