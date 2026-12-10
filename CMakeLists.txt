cmake_minimum_required(VERSION 3.16)
project(w11_156f1e06fa CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(GSB_BUILD_TESTS "Build the gsb::stream_trend test suite" ON)
option(GSB_BUILD_BENCH "Build the 5M-point performance benchmark" ON)
option(GSB_BUILD_EXAMPLES "Build the usage example" ON)

# Header-only, standard-library-only module.
add_library(gsb_trend INTERFACE)
target_include_directories(gsb_trend INTERFACE
    "${CMAKE_CURRENT_SOURCE_DIR}/include")

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    set(GSB_WARN_FLAGS -Wall -Wextra -Wpedantic)
endif()

if(GSB_BUILD_TESTS)
    enable_testing()
    add_executable(gsb_tests tests/test_stream_trend.cpp)
    target_link_libraries(gsb_tests PRIVATE gsb_trend)
    if(GSB_WARN_FLAGS)
        target_compile_options(gsb_tests PRIVATE ${GSB_WARN_FLAGS})
    endif()
    add_test(NAME gsb_tests COMMAND gsb_tests)
endif()

if(GSB_BUILD_BENCH)
    add_executable(gsb_bench bench/bench_5m.cpp)
    target_link_libraries(gsb_bench PRIVATE gsb_trend)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(gsb_bench PRIVATE -O3)
    endif()
endif()

if(GSB_BUILD_EXAMPLES)
    add_executable(gsb_demo examples/demo.cpp)
    target_link_libraries(gsb_demo PRIVATE gsb_trend)
    if(GSB_WARN_FLAGS)
        target_compile_options(gsb_demo PRIVATE ${GSB_WARN_FLAGS})
    endif()
endif()
