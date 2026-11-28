cmake_minimum_required(VERSION 3.16)
project(cab_audit LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(cab_audit STATIC
    src/cab_audit.cpp
)

target_include_directories(cab_audit PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_options(cab_audit PRIVATE
    -Wall
    -Wextra
    -Wconversion
    -Wsign-conversion
    -Werror
    -pedantic
)

enable_testing()

add_executable(cab_audit_tests
    tests/test_audit.cpp
)

target_include_directories(cab_audit_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/tests
)

target_compile_options(cab_audit_tests PRIVATE
    -Wall
    -Wextra
    -Wconversion
    -Wsign-conversion
    -Werror
    -pedantic
)

target_link_libraries(cab_audit_tests PRIVATE cab_audit)

add_test(NAME cab_audit_tests COMMAND cab_audit_tests)
