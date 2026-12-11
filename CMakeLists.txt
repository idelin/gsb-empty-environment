cmake_minimum_required(VERSION 3.16)
project(w12_588c26dc20 CXX)

option(GSB_BUILD_TESTS "Build GSB unit tests" ON)
option(GSB_BUILD_BENCHMARKS "Build GSB benchmarks" ON)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(gsb_graph STATIC
  src/graph.cpp
  src/canonical.cpp
  src/tree_canon.cpp
  src/cycle_canon.cpp
  src/hypercube_canon.cpp
  src/grid_canon.cpp
  src/twin.cpp
  src/general.cpp
  src/partition.cpp
  src/aut_counter.cpp
  src/cli_core.cpp
)
target_include_directories(gsb_graph PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_options(gsb_graph PRIVATE
  $<$<CXX_COMPILER_ID:AppleClang,Clang,GNU>:-Wall -Wextra -Wpedantic -O3>
)

add_executable(gsb_canonical src/main.cpp)
target_link_libraries(gsb_canonical PRIVATE gsb_graph)
target_compile_options(gsb_canonical PRIVATE
  $<$<CXX_COMPILER_ID:AppleClang,Clang,GNU>:-Wall -Wextra -Wpedantic -O3>
)

if(GSB_BUILD_TESTS)
  enable_testing()
  add_executable(gsb_tests tests/test_core.cpp)
  target_link_libraries(gsb_tests PRIVATE gsb_graph)
  target_compile_options(gsb_tests PRIVATE
    $<$<CXX_COMPILER_ID:AppleClang,Clang,GNU>:-Wall -Wextra -Wpedantic>
  )
  add_test(NAME core COMMAND gsb_tests)
endif()

if(GSB_BUILD_BENCHMARKS)
  add_executable(gsb_benchmark tools/benchmark.cpp)
  target_link_libraries(gsb_benchmark PRIVATE gsb_graph)
  target_compile_options(gsb_benchmark PRIVATE
    $<$<CXX_COMPILER_ID:AppleClang,Clang,GNU>:-O3>
  )
endif()
