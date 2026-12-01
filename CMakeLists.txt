cmake_minimum_required(VERSION 3.16)
project(h2guard VERSION 1.0.0 LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(h2guard INTERFACE)
target_include_directories(h2guard INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>)
target_compile_features(h2guard INTERFACE cxx_std_17)

option(H2GUARD_BUILD_TESTS "Build h2guard unit tests" ON)

if(H2GUARD_BUILD_TESTS)
    enable_testing()
    add_executable(h2guard_tests tests/test_h2guard.cpp)
    target_link_libraries(h2guard_tests PRIVATE h2guard)
    target_compile_options(h2guard_tests PRIVATE
        -Wall -Wextra -Wconversion -Werror -Wpedantic)
    add_test(NAME h2guard_tests COMMAND h2guard_tests)
endif()
