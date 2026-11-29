cmake_minimum_required(VERSION 3.16)
project(w30_09eea02b93 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Zero-warning gate for every target in this project.
add_library(elfsec_compile_options INTERFACE)
target_compile_options(
  elfsec_compile_options
  INTERFACE -std=c++17
            -Wall
            -Wextra
            -Wconversion
            -Werror)
target_include_directories(elfsec_compile_options INTERFACE
                           ${CMAKE_CURRENT_SOURCE_DIR}/include)

# Embeddable static library: headers + library interface only, no third-party
# dependencies.
add_library(elfsec STATIC src/elf_audit.cpp)
target_include_directories(elfsec PUBLIC
                           ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(elfsec PRIVATE elfsec_compile_options)

# Unit tests build synthetic in-memory ELF64 images (no linker required).
enable_testing()
add_executable(elfsec_tests tests/test_elf_audit.cpp)
target_include_directories(elfsec_tests PRIVATE
                           ${CMAKE_CURRENT_SOURCE_DIR}/tests)
target_link_libraries(elfsec_tests PRIVATE elfsec elfsec_compile_options)
add_test(NAME elfsec_tests COMMAND elfsec_tests)
