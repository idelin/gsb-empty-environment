cmake_minimum_required(VERSION 3.16)
project(ps_6ac1b32885 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(rstar_tree INTERFACE)
target_include_directories(rstar_tree INTERFACE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_features(rstar_tree INTERFACE cxx_std_17)

add_executable(rstar_tree_tests tests/test_rstar_tree.cpp)
target_link_libraries(rstar_tree_tests PRIVATE rstar_tree)
target_compile_options(rstar_tree_tests PRIVATE
    -Wall
    -Wextra
    -Wconversion
    -Werror
)

enable_testing()
add_test(NAME rstar_tree_tests COMMAND rstar_tree_tests)
