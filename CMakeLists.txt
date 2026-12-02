cmake_minimum_required(VERSION 3.16)
project(w03_6d560a6616 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(its_guard STATIC
    src/its_guard.cpp
)

target_include_directories(its_guard PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_options(its_guard PRIVATE
    -std=c++17
    -Wall
    -Wextra
    -Wconversion
    -Werror
    -Wpedantic
)

enable_testing()

add_executable(its_guard_tests
    tests/test_its_guard.cpp
)

target_link_libraries(its_guard_tests PRIVATE its_guard)

target_compile_options(its_guard_tests PRIVATE
    -std=c++17
    -Wall
    -Wextra
    -Wconversion
    -Werror
    -Wpedantic
)

add_test(NAME its_guard_unit_tests
    COMMAND its_guard_tests
)
