cmake_minimum_required(VERSION 3.16)
project(nand_ftl CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(nand_ftl INTERFACE)
add_library(nand_ftl::nand_ftl ALIAS nand_ftl)
target_include_directories(
  nand_ftl
  INTERFACE
    ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_features(nand_ftl INTERFACE cxx_std_17)

option(NAND_FTL_BUILD_TESTS "Build the NAND FTL simulation tests" ON)

if(NAND_FTL_BUILD_TESTS)
  enable_testing()

  add_executable(nand_ftl_tests tests/ftl_tests.cpp)
  target_link_libraries(nand_ftl_tests PRIVATE nand_ftl)
  target_compile_options(
    nand_ftl_tests
    PRIVATE
      -Wall
      -Wextra
      -Wconversion
      -Werror)
  if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND CMAKE_CXX_COMPILER_VERSION
                                                VERSION_GREATER_EQUAL 8)
    target_compile_options(nand_ftl_tests PRIVATE -Wpedantic)
  endif()

  add_test(NAME nand_ftl_tests COMMAND nand_ftl_tests)
endif()
