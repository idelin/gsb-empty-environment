cmake_minimum_required(VERSION 3.16)
project(ps_e7d532856f CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(memplan STATIC src/memory_planner.cpp)
target_include_directories(memplan PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>)

# Zero-warning contract for every target built by this project.
add_library(memplan_warnings INTERFACE)
target_compile_options(memplan_warnings INTERFACE
    -Wall -Wextra -Wconversion -Wpedantic -Werror)
target_link_libraries(memplan PRIVATE memplan_warnings)

option(MEMPLAN_BUILD_TESTS "Build memplan unit tests" ON)
if(MEMPLAN_BUILD_TESTS)
    enable_testing()
    add_executable(memplan_tests tests/test_memory_planner.cpp)
    target_link_libraries(memplan_tests PRIVATE memplan memplan_warnings)
    add_test(NAME memplan_tests COMMAND memplan_tests)
endif()

option(MEMPLAN_BUILD_DEMO "Build memplan demo" ON)
if(MEMPLAN_BUILD_DEMO)
    add_executable(memplan_demo demo/demo.cpp)
    target_link_libraries(memplan_demo PRIVATE memplan memplan_warnings)
endif()
