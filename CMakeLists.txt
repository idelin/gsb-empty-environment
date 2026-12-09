cmake_minimum_required(VERSION 3.20)
project(exact_ot LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(EXACT_OT_BUILD_TESTS "Build correctness tests" ON)
option(EXACT_OT_BUILD_BENCH "Build the benchmark driver" ON)

add_library(exact_ot OBJECT src/exact_ot.cpp)
target_include_directories(exact_ot PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>)
target_compile_features(exact_ot PUBLIC cxx_std_20)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(exact_ot PRIVATE -Wall -Wextra -Wpedantic -Wconversion -Wshadow)
endif()

if(EXACT_OT_BUILD_TESTS)
  enable_testing()
  add_executable(exact_ot_tests tests/test_exact_ot.cpp)
  target_link_libraries(exact_ot_tests PRIVATE exact_ot)
  add_test(NAME exact_ot_tests COMMAND exact_ot_tests)
endif()

if(EXACT_OT_BUILD_BENCH)
  add_executable(exact_ot_bench bench/benchmark.cpp)
  target_link_libraries(exact_ot_bench PRIVATE exact_ot)
endif()
