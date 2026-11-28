cmake_minimum_required(VERSION 3.16)
project(bfd_rfc5880 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(bfd_rfc5880 INTERFACE)
add_library(bfd ALIAS bfd_rfc5880)
add_library(bfd::bfd ALIAS bfd_rfc5880)
target_include_directories(
    bfd_rfc5880
    INTERFACE
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
        "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_features(bfd_rfc5880 INTERFACE cxx_std_17)

option(BFD_BUILD_TESTS "Build the BFD RFC 5880 tests" ON)

if(BFD_BUILD_TESTS)
    enable_testing()
    add_executable(bfd_rfc5880_tests tests/test_bfd.cpp)
    target_link_libraries(bfd_rfc5880_tests PRIVATE bfd_rfc5880)
    target_compile_options(
        bfd_rfc5880_tests
        PRIVATE
            -Wall
            -Wextra
            -Wconversion
            -Werror)
    add_test(NAME bfd_rfc5880_tests COMMAND bfd_rfc5880_tests)
endif()
