cmake_minimum_required(VERSION 3.16)
project(mcf_core CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(mcf STATIC src/min_cost_flow.cpp)
target_include_directories(mcf PUBLIC include)
target_compile_features(mcf PUBLIC cxx_std_20)

if(MSVC)
  target_compile_options(mcf PRIVATE /W4 /permissive-)
else()
  target_compile_options(mcf PRIVATE -Wall -Wextra -Wpedantic -Wconversion)
endif()

option(MCF_BUILD_TESTS "Build the correctness test suite" ON)
option(MCF_BUILD_BENCHMARK "Build the generated large-graph benchmark" ON)

if(MCF_BUILD_TESTS)
  enable_testing()
  add_executable(mcf_tests tests/test_min_cost_flow.cpp)
  target_link_libraries(mcf_tests PRIVATE mcf)
  add_test(NAME mcf_tests COMMAND mcf_tests)
endif()

if(MCF_BUILD_BENCHMARK)
  add_executable(mcf_benchmark bench/benchmark.cpp)
  target_link_libraries(mcf_benchmark PRIVATE mcf)
endif()
