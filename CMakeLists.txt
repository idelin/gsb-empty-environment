cmake_minimum_required(VERSION 3.16)
project(ps_343ee00710 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(tspec INTERFACE)
target_include_directories(tspec INTERFACE
    ${CMAKE_CURRENT_SOURCE_DIR}/include)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(tspec INTERFACE
        -std=c++17 -Wall -Wextra -Wconversion -Wsign-conversion
        -Wshadow -pedantic -Werror)
endif()

enable_testing()

add_executable(tspec_tests
    tests/test_main.cpp
    tests/test_numerics.cpp
    tests/test_flatten.cpp
    tests/test_rejection.cpp
    tests/test_unbiased.cpp)
target_include_directories(tspec_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/tests)
target_link_libraries(tspec_tests PRIVATE tspec)
add_test(NAME tspec_tests COMMAND tspec_tests)

add_executable(tspec_demo examples/demo.cpp)
target_link_libraries(tspec_demo PRIVATE tspec)
