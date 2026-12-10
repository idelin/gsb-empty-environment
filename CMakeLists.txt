cmake_minimum_required(VERSION 3.16)
project(w11_ef1d64cb48 CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(nearest_pair STATIC src/nearest_pair.cpp)
target_include_directories(nearest_pair PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_compile_options(nearest_pair PRIVATE -Wall -Wextra -Wpedantic)

enable_testing()

add_executable(nearest_pair_tests tests/test_nearest_pair.cpp)
target_link_libraries(nearest_pair_tests PRIVATE nearest_pair)
target_compile_options(nearest_pair_tests PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME nearest_pair_unit COMMAND nearest_pair_tests)

add_executable(nearest_pair_bench tools/benchmark.cpp)
target_link_libraries(nearest_pair_bench PRIVATE nearest_pair)
target_compile_options(nearest_pair_bench PRIVATE -Wall -Wextra -Wpedantic)

add_executable(nearest_pair_query_perf tools/query_perf.cpp)
target_link_libraries(nearest_pair_query_perf PRIVATE nearest_pair)
target_compile_options(nearest_pair_query_perf PRIVATE -Wall -Wextra -Wpedantic)
