cmake_minimum_required(VERSION 3.16)
project(w01_b2b3c2d686 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_library(ebpf_verify STATIC
    src/result.cpp
    src/util.cpp
    src/map_validator.cpp
    src/layout_validator.cpp
    src/tailcall_validator.cpp
    src/verifier.cpp)
target_include_directories(ebpf_verify PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_options(ebpf_verify PRIVATE
    -Wall -Wextra -Wconversion -Wsign-conversion -pedantic -Werror)

enable_testing()
add_subdirectory(tests)
