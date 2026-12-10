cmake_minimum_required(VERSION 3.16)
project(w11_2997d29beb CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(gsb_convex2d INTERFACE)
target_include_directories(gsb_convex2d INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
    target_compile_options(gsb_convex2d INTERFACE -Wall -Wextra -Wpedantic)
endif()

enable_testing()

add_executable(gsb_unit_tests tests/test_convex2d.cpp)
target_link_libraries(gsb_unit_tests PRIVATE gsb_convex2d)
add_test(NAME gsb_unit_tests COMMAND gsb_unit_tests)

add_executable(gsb_benchmark benchmarks/bench_convex2d.cpp)
target_link_libraries(gsb_benchmark PRIVATE gsb_convex2d)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
    target_compile_options(gsb_benchmark PRIVATE -O3 -march=native)
endif()

add_executable(gsb_accuracy_check benchmarks/accuracy_check.cpp)
target_link_libraries(gsb_accuracy_check PRIVATE gsb_convex2d)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
    target_compile_options(gsb_accuracy_check PRIVATE -O2)
endif()
