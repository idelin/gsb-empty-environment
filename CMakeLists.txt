cmake_minimum_required(VERSION 3.16)
project(ps_5e6886099f CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(mergetree INTERFACE)
target_include_directories(mergetree INTERFACE
    ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_features(mergetree INTERFACE cxx_std_17)

add_executable(mergetree_tests tests/test_main.cc)
target_link_libraries(mergetree_tests PRIVATE mergetree)
target_compile_options(mergetree_tests PRIVATE
    -Wall -Wextra -Wconversion -Wsign-conversion -Werror)

enable_testing()
add_test(NAME mergetree_acceptance COMMAND mergetree_tests)
