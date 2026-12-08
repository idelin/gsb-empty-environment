cmake_minimum_required(VERSION 3.20)
project(w09_4ec835fab2 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(GSB_LEX_BUILD_TESTS "Build lexical state machine tests" ON)
option(GSB_LEX_BUILD_BENCHMARK "Build lexical state machine throughput benchmark" ON)

add_library(gsb_lexical INTERFACE)
add_library(gsb::lexical ALIAS gsb_lexical)
target_include_directories(gsb_lexical INTERFACE
    "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_compile_features(gsb_lexical INTERFACE cxx_std_20)

if(CMAKE_CXX_COMPILER_ID MATCHES "(Clang|GNU)")
    target_compile_options(gsb_lexical INTERFACE -Wall -Wextra -Wpedantic)
endif()

if(GSB_LEX_BUILD_TESTS)
    enable_testing()
    add_executable(gsb_tests tests/test_lexical_state_machine.cpp)
    target_link_libraries(gsb_tests PRIVATE gsb_lexical)
    if(CMAKE_CXX_COMPILER_ID MATCHES "(Clang|GNU)")
        target_compile_options(gsb_tests PRIVATE -Werror)
    endif()
    add_test(NAME gsb_lexical_equivalence COMMAND gsb_tests)
endif()

if(GSB_LEX_BUILD_BENCHMARK)
    add_executable(gsb_benchmark bench/bench_throughput.cpp)
    target_link_libraries(gsb_benchmark PRIVATE gsb_lexical)
    if(CMAKE_CXX_COMPILER_ID MATCHES "(Clang|GNU)")
        target_compile_options(gsb_benchmark PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()
endif()
