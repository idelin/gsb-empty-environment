cmake_minimum_required(VERSION 3.16)
project(prefix_index LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(prefix_index STATIC src/prefix_index.cpp)
add_library(prefix_index::prefix_index ALIAS prefix_index)
target_include_directories(prefix_index PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>)
target_compile_features(prefix_index PUBLIC cxx_std_20)

option(PREFIX_INDEX_BUILD_TESTS "Build tests" ON)
option(PREFIX_INDEX_BUILD_BENCH "Build benchmark" ON)

if(PREFIX_INDEX_BUILD_TESTS)
  enable_testing()
  add_executable(prefix_index_tests tests/prefix_index_tests.cpp)
  target_link_libraries(prefix_index_tests PRIVATE prefix_index)
  add_test(NAME prefix_index_tests COMMAND prefix_index_tests)
endif()

if(PREFIX_INDEX_BUILD_BENCH)
  add_executable(prefix_bench bench/prefix_bench.cpp)
  target_link_libraries(prefix_bench PRIVATE prefix_index)
endif()
