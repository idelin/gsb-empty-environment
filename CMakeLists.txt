cmake_minimum_required(VERSION 3.16)
project(f2fsscan LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(f2fsscan STATIC
  src/f2fsscan.cpp
)

target_include_directories(f2fsscan
  PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)

target_compile_options(f2fsscan
  PRIVATE
    -std=c++17
    -Wall
    -Wextra
    -Wconversion
    -Werror
)

enable_testing()

add_executable(f2fsscan_tests
  tests/test_f2fsscan.cpp
)

target_include_directories(f2fsscan_tests
  PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/tests
)

target_link_libraries(f2fsscan_tests
  PRIVATE
    f2fsscan
)

target_compile_options(f2fsscan_tests
  PRIVATE
    -std=c++17
    -Wall
    -Wextra
    -Wconversion
    -Werror
)

add_test(NAME f2fsscan_tests COMMAND f2fsscan_tests)
