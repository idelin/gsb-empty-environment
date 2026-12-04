cmake_minimum_required(VERSION 3.16)
project(masstree_index CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(masstree INTERFACE include/masstree/masstree.hpp)
target_include_directories(masstree INTERFACE
    "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_compile_options(masstree INTERFACE
    -Wall -Wextra -Wconversion -Werror)

find_package(Threads REQUIRED)

add_executable(masstree_test tests/masstree_test.cpp)
target_link_libraries(masstree_test PRIVATE masstree Threads::Threads)
target_compile_options(masstree_test PRIVATE
    -Wall -Wextra -Wconversion -Werror)

enable_testing()
add_test(NAME masstree_test COMMAND masstree_test)
