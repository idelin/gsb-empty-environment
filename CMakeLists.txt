cmake_minimum_required(VERSION 3.16)
project(w10b3_bd73eed629 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  add_compile_options(-Wall -Wextra -Wpedantic)
  if(NOT CMAKE_BUILD_TYPE STREQUAL "Debug")
    add_compile_options(-O3)
  endif()
endif()

# Header-only embeddable module.
add_library(ragg_range_aggregator INTERFACE)
target_include_directories(ragg_range_aggregator INTERFACE
  ${CMAKE_CURRENT_SOURCE_DIR})

option(RAGG_BUILD_TESTS "Build ragg correctness tests" ON)
option(RAGG_BUILD_BENCH "Build ragg benchmark" ON)

if(RAGG_BUILD_TESTS)
  enable_testing()
  add_executable(ra_tests tests/test_range_aggregator.cpp)
  target_link_libraries(ra_tests PRIVATE ragg_range_aggregator)
  add_test(NAME ragg_tests COMMAND ra_tests)
endif()

if(RAGG_BUILD_BENCH)
  add_executable(ra_bench bench/bench_range_agg.cpp)
  target_link_libraries(ra_bench PRIVATE ragg_range_aggregator)
endif()

option(RAGG_BUILD_EXAMPLES "Build ragg embedding example" ON)
if(RAGG_BUILD_EXAMPLES)
  add_executable(ra_example examples/example_host.cpp)
  target_link_libraries(ra_example PRIVATE ragg_range_aggregator)
endif()
