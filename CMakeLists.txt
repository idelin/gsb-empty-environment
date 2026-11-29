cmake_minimum_required(VERSION 3.16)
project(w30_3b29abb843 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_library(webp_guard STATIC
    src/webp_guard.cpp
)

target_include_directories(webp_guard PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_options(webp_guard PRIVATE
    -Wall
    -Wextra
    -Wconversion
    -Werror
)

enable_testing()

add_executable(webp_guard_test
    tests/webp_guard_test.cpp
)

target_link_libraries(webp_guard_test PRIVATE webp_guard)

target_compile_options(webp_guard_test PRIVATE
    -Wall
    -Wextra
    -Wconversion
    -Werror
)

add_test(NAME webp_guard_test COMMAND webp_guard_test)
