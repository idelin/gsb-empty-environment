cmake_minimum_required(VERSION 3.16)
project(cnested LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

add_library(cnested
  src/nesting.cpp
)
target_include_directories(cnested
  PUBLIC  ${CMAKE_CURRENT_SOURCE_DIR}/include
  PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src
)
target_compile_options(cnested PRIVATE -Wall -Wextra -Wpedantic)

enable_testing()
add_executable(cnested_tests tests/test_main.cpp)
target_link_libraries(cnested_tests PRIVATE cnested)
target_include_directories(cnested_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/src)
add_test(NAME cnested_tests COMMAND cnested_tests)

add_executable(cnested_demo examples/demo.cpp)
target_link_libraries(cnested_demo PRIVATE cnested)
target_include_directories(cnested_demo PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/src)

add_executable(cnested_bench examples/bench_fast.cpp)
target_link_libraries(cnested_bench PRIVATE cnested)
target_include_directories(cnested_bench PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/src)

add_executable(cnested_precision examples/precision.cpp)
target_link_libraries(cnested_precision PRIVATE cnested)
target_include_directories(cnested_precision PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/src)

add_executable(cnested_memcheck examples/memcheck.cpp)
target_link_libraries(cnested_memcheck PRIVATE cnested)
target_include_directories(cnested_memcheck PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/src)
