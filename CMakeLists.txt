cmake_minimum_required(VERSION 3.16)
project(page_btree CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(page_btree
    src/page_store.cpp
    src/bplus_tree.cpp
)
add_library(btree::page_btree ALIAS page_btree)

target_include_directories(page_btree
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(page_btree PRIVATE
        -Wall -Wextra -Wconversion -Werror
    )
endif()

option(BTREE_BUILD_TESTS "Build page B+ tree tests" ON)
if(BTREE_BUILD_TESTS)
    enable_testing()
    add_executable(page_btree_tests tests/test_bplus_tree.cpp)
    target_link_libraries(page_btree_tests PRIVATE page_btree)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(page_btree_tests PRIVATE
            -Wall -Wextra -Wconversion -Werror
        )
    endif()
    add_test(NAME page_btree_tests COMMAND page_btree_tests)
endif()
