cmake_minimum_required(VERSION 3.16)
project(w10_5587184b4e CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(GSB_BUILD_TESTS "Build log_prob_metrics unit tests" ON)
option(GSB_BUILD_BENCHMARKS "Build log_prob_metrics benchmark" ON)
option(GSB_BUILD_EXAMPLES "Build log_prob_metrics examples" ON)

add_library(gsb_log_prob_metrics INTERFACE)
target_include_directories(gsb_log_prob_metrics INTERFACE
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
    "$<INSTALL_INTERFACE:include>")

install(FILES include/gsb/log_prob_metrics.hpp
        DESTINATION include/gsb)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    set(GSB_WARNING_FLAGS -Wall -Wextra -Wpedantic -Wconversion -Wshadow)
endif()

if(GSB_BUILD_TESTS)
    enable_testing()
    add_executable(test_log_prob_metrics tests/test_log_prob_metrics.cpp)
    target_link_libraries(test_log_prob_metrics PRIVATE gsb_log_prob_metrics)
    target_compile_options(test_log_prob_metrics PRIVATE ${GSB_WARNING_FLAGS})
    add_test(NAME log_prob_metrics COMMAND test_log_prob_metrics)
endif()

if(GSB_BUILD_BENCHMARKS)
    add_executable(bench_log_prob_metrics bench/bench_log_prob_metrics.cpp)
    target_link_libraries(bench_log_prob_metrics PRIVATE gsb_log_prob_metrics)
    target_compile_options(bench_log_prob_metrics PRIVATE ${GSB_WARNING_FLAGS} -O2)
endif()

if(GSB_BUILD_EXAMPLES)
    add_executable(routing_example examples/routing_example.cpp)
    target_link_libraries(routing_example PRIVATE gsb_log_prob_metrics)
    target_compile_options(routing_example PRIVATE ${GSB_WARNING_FLAGS})
endif()
