cmake_minimum_required(VERSION 3.16)
project(bw_tree_index CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(Threads REQUIRED)

add_library(bw_tree STATIC
    src/epoch_manager.cpp
)
target_include_directories(bw_tree PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)
target_link_libraries(bw_tree PUBLIC Threads::Threads)
target_compile_options(bw_tree PRIVATE
    -Wall -Wextra -Wconversion -Werror
)

include(CTest)
if(BUILD_TESTING)
    add_executable(bw_tree_tests tests/bw_tree_tests.cpp)
    target_link_libraries(bw_tree_tests PRIVATE bw_tree)
    target_compile_options(bw_tree_tests PRIVATE
        -Wall -Wextra -Wconversion -Werror
    )
    add_test(NAME bw_tree_tests COMMAND bw_tree_tests)
endif()
