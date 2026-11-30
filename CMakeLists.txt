cmake_minimum_required(VERSION 3.16)

project(cxl_hdm_decoder VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(CXL_BUILD_TESTS "Build the CXL HDM decoder unit tests" ON)
option(CXL_BUILD_EXAMPLES "Build the CXL HDM decoder example" ON)

# The library must compile warning-free with the strict flag set.
set(CXL_WARNINGS -Wall -Wextra -Wconversion -Werror)

add_library(cxl_headers INTERFACE)
target_include_directories(cxl_headers INTERFACE
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>)
target_compile_features(cxl_headers INTERFACE cxx_std_17)

# Header-only interface target, plus a linkable static library.
add_library(cxl::cxl ALIAS cxl_headers)

add_library(cxl_mem STATIC src/cxl_core.cpp)
add_library(cxl::cxl_mem ALIAS cxl_mem)
target_link_libraries(cxl_mem PUBLIC cxl_headers)
target_compile_options(cxl_mem PRIVATE ${CXL_WARNINGS})

if(CXL_BUILD_TESTS)
  enable_testing()
  add_executable(cxl_tests tests/test_cxl.cpp)
  target_link_libraries(cxl_tests PRIVATE cxl_headers)
  target_compile_options(cxl_tests PRIVATE ${CXL_WARNINGS})
  add_test(NAME cxl_tests COMMAND cxl_tests)
endif()

if(CXL_BUILD_EXAMPLES)
  add_executable(cxl_example examples/example.cpp)
  target_link_libraries(cxl_example PRIVATE cxl_mem)
  target_compile_options(cxl_example PRIVATE ${CXL_WARNINGS})
endif()
