cmake_minimum_required(VERSION 3.16)
project(gsb_jail_tree CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(gsb_jail_tree INTERFACE)
target_include_directories(gsb_jail_tree INTERFACE
    "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_compile_features(gsb_jail_tree INTERFACE cxx_std_20)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
    target_compile_options(gsb_jail_tree INTERFACE
        -Wall -Wextra -Wpedantic)
endif()

enable_testing()

add_executable(jail_tree_tests tests/test_jail_tree.cpp)
target_link_libraries(jail_tree_tests PRIVATE gsb_jail_tree)
add_test(NAME jail_tree_tests COMMAND jail_tree_tests)

add_executable(jail_tree_demo examples/basic_usage.cpp)
target_link_libraries(jail_tree_demo PRIVATE gsb_jail_tree)
