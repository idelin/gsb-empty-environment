cmake_minimum_required(VERSION 3.16)
project(nn_cp_high_performance_host VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(nn_cp INTERFACE)
add_library(nncp::nn_cp ALIAS nn_cp)
target_include_directories(nn_cp INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>)

if(APPLE)
    target_link_libraries(nn_cp INTERFACE "-framework Accelerate")
endif()

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    add_compile_options(-Wall -Wextra -Wpedantic)
    if(APPLE)
        add_compile_options(-Wno-deprecated-declarations)
    endif()
endif()

option(NNCP_BUILD_TESTS "Build NN-CP tests" ON)
option(NNCP_BUILD_BENCHMARKS "Build NN-CP benchmarks" ON)
option(NNCP_BUILD_EXAMPLES "Build NN-CP examples" ON)

if(NNCP_BUILD_TESTS)
    enable_testing()
    add_executable(nn_cp_tests tests/test_nn_cp.cpp)
    target_link_libraries(nn_cp_tests PRIVATE nn_cp)
    add_test(NAME nn_cp_unit COMMAND nn_cp_tests)
endif()

if(NNCP_BUILD_BENCHMARKS)
    add_executable(nn_cp_perf bench/nn_cp_perf.cpp)
    target_link_libraries(nn_cp_perf PRIVATE nn_cp)
    add_test(
        NAME nn_cp_perf_rank32_budget
        COMMAND nn_cp_perf
                --scenario random
                --rank 32
                --tol 0.05
                --max-iter 3
                --inner-passes 4
                --seed 20261210
                --strict-budget)
    set_tests_properties(nn_cp_perf_rank32_budget PROPERTIES TIMEOUT 180)
    add_test(
        NAME nn_cp_perf_collinear_1pct
        COMMAND nn_cp_perf
                --scenario collinear
                --rank 32
                --tol 0.01
                --max-iter 8
                --inner-passes 4
                --seed 20261210
                --strict-budget)
    set_tests_properties(nn_cp_perf_collinear_1pct PROPERTIES TIMEOUT 180)
endif()

if(NNCP_BUILD_EXAMPLES)
    add_executable(nn_cp_example examples/basic_usage.cpp)
    target_link_libraries(nn_cp_example PRIVATE nn_cp)
endif()
