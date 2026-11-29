cmake_minimum_required(VERSION 3.16)
project(w30_a2d6b25dfd CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_library(acpivfy INTERFACE)
target_include_directories(acpivfy INTERFACE
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>")
target_compile_features(acpivfy INTERFACE cxx_std_17)

add_executable(acpivfy_tests
    tests/test_verifier.cpp)
target_link_libraries(acpivfy_tests PRIVATE acpivfy)
target_include_directories(acpivfy_tests PRIVATE tests)
target_compile_options(acpivfy_tests PRIVATE
    -Wall -Wextra -Wconversion -Werror)

enable_testing()
add_test(NAME acpivfy_tests COMMAND acpivfy_tests)
