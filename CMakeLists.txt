cmake_minimum_required(VERSION 3.16)
project(w05_abf7f5b248 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_library(integrity src/integrity.cpp)
target_include_directories(integrity PUBLIC include)

enable_testing()
add_executable(test_integrity tests/test_integrity.cpp)
target_link_libraries(test_integrity PRIVATE integrity)
add_test(NAME integrity COMMAND test_integrity)
