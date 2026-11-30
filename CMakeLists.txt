cmake_minimum_required(VERSION 3.16)
project(w01_29abf3c8fc CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_library(tpmattest
    src/sha256.cpp
    src/sha384.cpp
    src/event_log.cpp
)
target_include_directories(tpmattest PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_options(tpmattest PRIVATE
    -std=c++17
    -Wall
    -Wextra
    -Wconversion
    -Wsign-conversion
    -Werror
)

enable_testing()
add_executable(tpmattest_tests tests/test_main.cpp)
target_sources(tpmattest_tests PRIVATE
    tests/test_hash.cpp
    tests/test_event_log.cpp
)
target_link_libraries(tpmattest_tests PRIVATE tpmattest)
target_compile_options(tpmattest_tests PRIVATE
    -std=c++17
    -Wall
    -Wextra
    -Wconversion
    -Wsign-conversion
    -Werror
)
add_test(NAME tpmattest_tests COMMAND tpmattest_tests)
