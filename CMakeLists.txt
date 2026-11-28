cmake_minimum_required(VERSION 3.16)
project(w29_42a3b92c55 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Zero-warning policy required by the security scanner contract.
add_library(cpio_audit_compile_options INTERFACE)
target_compile_options(cpio_audit_compile_options INTERFACE
    -Wall
    -Wextra
    -Wconversion
    -Werror
)

# Embeddable static library: public header + implementation only, no
# third-party dependencies.
add_library(cpio_audit STATIC
    src/cpio_audit.cpp
)
target_include_directories(cpio_audit PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_link_libraries(cpio_audit PRIVATE cpio_audit_compile_options)

# Unit tests (self contained, no external test framework).
enable_testing()
add_executable(cpio_audit_tests
    tests/test_cpio_audit.cpp
)
target_include_directories(cpio_audit_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/tests
)
target_link_libraries(cpio_audit_tests PRIVATE
    cpio_audit
    cpio_audit_compile_options
)
add_test(NAME cpio_audit_tests COMMAND cpio_audit_tests)
