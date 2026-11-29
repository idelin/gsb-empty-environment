cmake_minimum_required(VERSION 3.16)
project(ps_2c5576c693 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(cake INTERFACE)
target_include_directories(cake INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>)
target_compile_features(cake INTERFACE cxx_std_17)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(cake INTERFACE
        -Wall -Wextra -Wconversion -Werror)
endif()

enable_testing()
add_executable(cake_tests tests/cake_tests.cpp)
target_link_libraries(cake_tests PRIVATE cake)
add_test(NAME cake_tests COMMAND cake_tests)
