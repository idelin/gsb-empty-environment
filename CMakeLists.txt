cmake_minimum_required(VERSION 3.20)
project(gsb_color_forest LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(gsb_color_forest INTERFACE)
target_include_directories(gsb_color_forest INTERFACE
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>)
target_compile_features(gsb_color_forest INTERFACE cxx_std_20)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(gsb_color_forest INTERFACE -Wall -Wextra -Wpedantic)
endif()

option(GSB_BUILD_TESTS "Build exhaustive and stress tests" ON)
option(GSB_BUILD_BENCH "Build benchmark and CLI" ON)

if(GSB_BUILD_TESTS)
  enable_testing()
  add_executable(gsb_tests tests/test_color_forest.cpp)
  target_link_libraries(gsb_tests PRIVATE gsb_color_forest)
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(gsb_tests PRIVATE -Wno-unused-parameter)
  endif()
  add_test(NAME gsb_color_forest_tests COMMAND gsb_tests)

  add_executable(gsb_reusable_tests tests/test_reusable.cpp)
  target_link_libraries(gsb_reusable_tests PRIVATE gsb_color_forest)
  add_test(NAME gsb_reusable_tests COMMAND gsb_reusable_tests)
endif()

if(GSB_BUILD_BENCH)
  add_executable(gsb_cli src/cli.cpp)
  target_link_libraries(gsb_cli PRIVATE gsb_color_forest)

  add_executable(gsb_bench bench/bench.cpp)
  target_link_libraries(gsb_bench PRIVATE gsb_color_forest)
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(gsb_bench PRIVATE -O3)
  endif()
endif()
