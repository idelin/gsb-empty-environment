cmake_minimum_required(VERSION 3.16)
project(ext4_extent_tree VERSION 1.0.0 LANGUAGES CXX)

add_library(ext4_extent_tree INTERFACE)
add_library(ext4::extent_tree ALIAS ext4_extent_tree)
target_include_directories(
    ext4_extent_tree
    INTERFACE
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>)
target_compile_features(ext4_extent_tree INTERFACE cxx_std_17)

include(CTest)
if(BUILD_TESTING)
    add_executable(ext4_extent_tree_test tests/ext4_extent_tree_test.cpp)
    target_link_libraries(ext4_extent_tree_test PRIVATE ext4_extent_tree)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(
            ext4_extent_tree_test
            PRIVATE
                -std=c++17
                -Wall
                -Wextra
                -Wconversion
                -Werror)
    endif()
    add_test(NAME ext4_extent_tree_test COMMAND ext4_extent_tree_test)
endif()
