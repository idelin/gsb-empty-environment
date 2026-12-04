cmake_minimum_required(VERSION 3.16)
project(elf_linker_kernel CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

add_library(elf_linker
    src/elf_parser.cpp
    src/archive_parser.cpp
    src/linker.cpp
)

target_include_directories(elf_linker PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_compile_options(elf_linker PRIVATE
    -Wall
    -Wextra
    -Wconversion
    -Werror
    -Wshadow
)

add_executable(elf_linker_tests
    tests/test_elf_linker.cpp
)

target_link_libraries(elf_linker_tests PRIVATE elf_linker)

target_compile_options(elf_linker_tests PRIVATE
    -Wall
    -Wextra
    -Wconversion
    -Werror
    -Wshadow
)

enable_testing()
add_test(NAME elf_linker_tests COMMAND elf_linker_tests)
