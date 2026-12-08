cmake_minimum_required(VERSION 3.16)
project(toml_stream CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(toml_stream INTERFACE)
add_library(toml_stream::toml_stream ALIAS toml_stream)
target_include_directories(
    toml_stream
    INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>)
target_compile_features(toml_stream INTERFACE cxx_std_20)

include(CTest)
if(BUILD_TESTING)
    add_executable(toml_stream_tests tests/test_toml_stream.cpp)
    target_link_libraries(toml_stream_tests PRIVATE toml_stream::toml_stream)
    add_test(NAME toml_stream_tests COMMAND toml_stream_tests)
endif()

option(TOML_STREAM_BUILD_BENCHMARK "Build the throughput benchmark" OFF)
if(TOML_STREAM_BUILD_BENCHMARK)
    add_executable(toml_stream_benchmark bench/throughput.cpp)
    target_link_libraries(toml_stream_benchmark PRIVATE toml_stream::toml_stream)
endif()
