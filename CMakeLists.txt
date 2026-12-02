cmake_minimum_required(VERSION 3.16)
project(ps_19e82ec818 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_library(loop_analysis INTERFACE)
target_include_directories(loop_analysis INTERFACE
  ${CMAKE_CURRENT_SOURCE_DIR}/include)

enable_testing()
add_executable(test_loop_analysis tests/test_loop_analysis.cpp)
target_link_libraries(test_loop_analysis PRIVATE loop_analysis)
add_test(NAME loop_analysis COMMAND test_loop_analysis)
