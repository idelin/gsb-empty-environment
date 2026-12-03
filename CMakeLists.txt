cmake_minimum_required(VERSION 3.16)
project(ps_79e2049d93 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(int4_group_quant INTERFACE)
target_include_directories(int4_group_quant INTERFACE
    ${CMAKE_CURRENT_SOURCE_DIR}/include)

add_executable(test_int4_group_quant
    tests/test_int4_group_quant.cpp)
target_link_libraries(test_int4_group_quant PRIVATE int4_group_quant)
target_compile_options(test_int4_group_quant PRIVATE
    -Wall -Wextra -Wconversion -Werror -pedantic)

enable_testing()
add_test(NAME int4_group_quant_tests
    COMMAND test_int4_group_quant)
