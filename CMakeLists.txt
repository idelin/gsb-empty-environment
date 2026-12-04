cmake_minimum_required(VERSION 3.16)
project(ps_318567af09 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(delta_binary_packed STATIC src/delta_binary_packed.cpp)
target_include_directories(delta_binary_packed PUBLIC include)
target_compile_options(delta_binary_packed PRIVATE
    -Wall -Wextra -Wconversion -Wsign-conversion -pedantic)

enable_testing()
add_executable(delta_packed_tests tests/test_delta_binary_packed.cpp)
target_link_libraries(delta_packed_tests PRIVATE delta_binary_packed)
target_compile_options(delta_packed_tests PRIVATE
    -Wall -Wextra -Wconversion -Wsign-conversion -pedantic)
add_test(NAME delta_packed_tests COMMAND delta_packed_tests)
