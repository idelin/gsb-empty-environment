cmake_minimum_required(VERSION 3.16)
project(w09_ac70a6adfb CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(BYTEPIPE_BUILD_TESTS "Build bytepipe correctness tests" ON)
option(BYTEPIPE_BUILD_BENCH "Build bytepipe throughput benchmark" ON)
option(BYTEPIPE_BUILD_CLI "Build bytepipe command line tool" ON)

# Header-only C++17 core. Consumers can #include "bytepipe/bytepipe.hpp"
# directly or link against the bytepipe_core interface target.
add_library(bytepipe_core INTERFACE)
target_include_directories(bytepipe_core INTERFACE
    ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_features(bytepipe_core INTERFACE cxx_std_17)

# Stable C ABI wrapper (src/bytepipe_c.cpp).
add_library(bytepipe_c STATIC src/bytepipe_c.cpp)
target_link_libraries(bytepipe_c PUBLIC bytepipe_core)
set_target_properties(bytepipe_c PROPERTIES POSITION_INDEPENDENT_CODE ON)

if(BYTEPIPE_BUILD_CLI)
  add_executable(bytepipe_cli tools/bytepipe_cli.cpp)
  target_link_libraries(bytepipe_cli PRIVATE bytepipe_core)
endif()

if(BYTEPIPE_BUILD_TESTS)
  enable_testing()

  add_executable(bytepipe_tests tests/test_bytepipe.cpp)
  target_link_libraries(bytepipe_tests PRIVATE bytepipe_core bytepipe_c)
  add_test(NAME bytepipe_unit COMMAND bytepipe_tests)

  if(BYTEPIPE_BUILD_CLI)
    add_test(NAME bytepipe_cli_smoke
             COMMAND /bin/sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/cli_smoke.sh
                     $<TARGET_FILE:bytepipe_cli>)
  endif()
endif()

if(BYTEPIPE_BUILD_BENCH)
  add_executable(bytepipe_bench bench/bench_bytepipe.cpp)
  target_link_libraries(bytepipe_bench PRIVATE bytepipe_core)
  add_test(NAME bytepipe_bench_smoke COMMAND bytepipe_bench --smoke)
endif()

foreach(target_name bytepipe_c bytepipe_cli bytepipe_tests bytepipe_bench)
  if(TARGET ${target_name})
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
      target_compile_options(${target_name} PRIVATE
          -Wall -Wextra -Wpedantic -Wshadow -Wconversion)
    endif()
  endif()
endforeach()
