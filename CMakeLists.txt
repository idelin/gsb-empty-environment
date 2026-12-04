cmake_minimum_required(VERSION 3.16)
project(ps_8bb33eab41 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(Threads REQUIRED)

add_library(writecache_core STATIC
    src/writecache_engine.cpp
    src/devices.cpp
)

target_include_directories(writecache_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_options(writecache_core PRIVATE
    -Wall
    -Wextra
    -Wconversion
    -Wsign-conversion
    -Werror
    -Wpedantic
)
target_link_libraries(writecache_core PUBLIC Threads::Threads)

enable_testing()

add_executable(writecache_tests
    tests/writecache_tests.cpp
)

target_link_libraries(writecache_tests PRIVATE writecache_core)

target_compile_options(writecache_tests PRIVATE
    -Wall
    -Wextra
    -Wconversion
    -Wsign-conversion
    -Werror
    -Wpedantic
)

add_test(NAME writecache_tests COMMAND writecache_tests)

add_executable(writecache_example
    examples/basic_usage.cpp
)

target_link_libraries(writecache_example PRIVATE writecache_core)

target_compile_options(writecache_example PRIVATE
    -Wall
    -Wextra
    -Wconversion
    -Wsign-conversion
    -Werror
    -Wpedantic
)
