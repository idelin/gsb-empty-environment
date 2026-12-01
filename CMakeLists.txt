cmake_minimum_required(VERSION 3.16)
project(ps_890c3742e5 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(extsort STATIC
    src/sorter.cpp
    src/block_store.cpp
)
target_include_directories(extsort PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_include_directories(extsort PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)
target_compile_options(extsort PRIVATE
    -Wall -Wextra -Wconversion -Werror -pedantic
)

option(EXTSORT_BUILD_TESTS "Build extsort tests" ON)
if(EXTSORT_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

option(EXTSORT_BUILD_EXAMPLES "Build extsort examples" ON)
if(EXTSORT_BUILD_EXAMPLES)
    add_subdirectory(examples)
endif()
