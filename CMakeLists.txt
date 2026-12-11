cmake_minimum_required(VERSION 3.16)

project(robust_regression VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(robust_regression INTERFACE)
add_library(robust_regression::robust_regression ALIAS robust_regression)

target_include_directories(
  robust_regression
  INTERFACE
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>)
target_compile_features(robust_regression INTERFACE cxx_std_20)

if(MSVC)
  target_compile_options(robust_regression INTERFACE /W4)
else()
  target_compile_options(
    robust_regression
    INTERFACE
    -Wall -Wextra -Wpedantic -Wconversion -Wshadow)
endif()

option(ROBUST_REGRESSION_BUILD_TESTS "Build the regression test suite" ON)
option(ROBUST_REGRESSION_BUILD_BENCHMARKS "Build throughput benchmark" ON)
option(ROBUST_REGRESSION_ENABLE_SANITIZERS
       "Build tests with address and undefined behavior sanitizers"
       OFF)

if(ROBUST_REGRESSION_BUILD_TESTS)
  enable_testing()
  add_executable(robust_regression_tests tests/robust_regression_tests.cpp)
  target_link_libraries(robust_regression_tests PRIVATE robust_regression)
  if(ROBUST_REGRESSION_ENABLE_SANITIZERS AND NOT MSVC)
    target_compile_options(robust_regression_tests PRIVATE
                           -fsanitize=address,undefined
                           -fno-omit-frame-pointer)
    target_link_options(robust_regression_tests PRIVATE
                        -fsanitize=address,undefined)
  endif()
  add_test(NAME robust_regression.core
           COMMAND robust_regression_tests --quick)
  add_test(NAME robust_regression.stress
           COMMAND robust_regression_tests --stress)
endif()

if(ROBUST_REGRESSION_BUILD_BENCHMARKS)
  add_executable(robust_regression_bench
                 benchmarks/streaming_benchmark.cpp)
  target_link_libraries(robust_regression_bench PRIVATE robust_regression)
  add_test(NAME robust_regression.throughput
           COMMAND robust_regression_bench --samples 300000 --dimension 16
                   --minimum-throughput 300000)
  set_tests_properties(robust_regression.throughput PROPERTIES
                       LABELS benchmark)
endif()

install(DIRECTORY include/ DESTINATION include)
install(TARGETS robust_regression EXPORT robust_regressionTargets)
install(
  EXPORT robust_regressionTargets
  NAMESPACE robust_regression::
  DESTINATION lib/cmake/robust_regression)
