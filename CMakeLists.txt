cmake_minimum_required(VERSION 3.16)
project(w10b2_d25c022ab7 CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(etf_stream INTERFACE)
target_include_directories(etf_stream INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>)

add_executable(etf_tests tests/test_stream.cpp)
target_link_libraries(etf_tests PRIVATE etf_stream)
target_compile_options(etf_tests PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
enable_testing()
add_test(NAME etf_stream_tests COMMAND etf_tests)

add_executable(etf_bench bench/bench_etf.cpp)
target_link_libraries(etf_bench PRIVATE etf_stream)
target_compile_options(etf_bench PRIVATE -O3 -Wall -Wextra -Wpedantic)
