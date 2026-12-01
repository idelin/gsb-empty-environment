cmake_minimum_required(VERSION 3.16)
project(ps_f61c38125e CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "Build type" FORCE)
endif()

add_library(cowbtree STATIC
    src/crc32c.cpp
    src/page_format.cpp
    src/page_pool.cpp
    src/btree.cpp
)

target_include_directories(cowbtree PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_options(cowbtree PRIVATE
    -std=c++17
    -Wall
    -Wextra
    -Wconversion
    -Werror
    -Wshadow
    -Wpedantic
)

add_executable(cowbtree_tests tests/test_cow_btree.cpp)
target_link_libraries(cowbtree_tests PRIVATE cowbtree)
target_compile_options(cowbtree_tests PRIVATE
    -std=c++17
    -Wall
    -Wextra
    -Wconversion
    -Werror
    -Wshadow
    -Wpedantic
)

enable_testing()
add_test(NAME cowbtree_unit_tests COMMAND cowbtree_tests)
