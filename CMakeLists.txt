cmake_minimum_required(VERSION 3.16)
project(w10b4_05014c7dfd CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(composition_stream INTERFACE)
target_include_directories(composition_stream INTERFACE
  "${CMAKE_CURRENT_SOURCE_DIR}/include")

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(composition_stream INTERFACE
    -Wall -Wextra -Wpedantic)
endif()

enable_testing()

add_executable(test_composition_stream tests/test_composition_stream.cpp)
target_link_libraries(test_composition_stream PRIVATE composition_stream)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(test_composition_stream PRIVATE -O2 -Wshadow)
endif()
add_test(NAME composition_stream_invariants
  COMMAND test_composition_stream)

add_executable(bench_composition_stream bench/bench_composition_stream.cpp)
target_link_libraries(bench_composition_stream PRIVATE composition_stream)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(bench_composition_stream PRIVATE
    -O3 -ffast-math -fno-math-errno)
endif()
