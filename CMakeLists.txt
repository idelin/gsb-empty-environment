cmake_minimum_required(VERSION 3.16)
project(ps_0820780f70 CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# Header-only, zero-dependency LRU-K engine library.
add_library(lru_k INTERFACE)
add_library(lru_k::lru_k ALIAS lru_k)
target_include_directories(lru_k INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>)
target_compile_features(lru_k INTERFACE cxx_std_17)

# The task mandates -std=c++17 -Wall -Wextra -Wconversion -Werror with zero
# warnings; -Wshadow/-Wpedantic are added as extra strictness for our own TUs
# that instantiate the header.
function(lruk_apply_strict_warnings target)
    target_compile_options(${target} PRIVATE
        -std=c++17
        -Wall
        -Wextra
        -Wconversion
        -Werror
        -Wshadow
        -Wpedantic)
endfunction()

option(LRU_K_BUILD_TESTS "Build the LRU-K test suite" ON)
option(LRU_K_BUILD_EXAMPLES "Build the LRU-K usage example" ON)

if(LRU_K_BUILD_TESTS)
    enable_testing()
    add_executable(lru_k_tests tests/test_lru_k.cpp)
    target_link_libraries(lru_k_tests PRIVATE lru_k)
    lruk_apply_strict_warnings(lru_k_tests)
    add_test(NAME lru_k_tests COMMAND lru_k_tests)
endif()

if(LRU_K_BUILD_EXAMPLES)
    add_executable(lru_k_example examples/basic_usage.cpp)
    target_link_libraries(lru_k_example PRIVATE lru_k)
    lruk_apply_strict_warnings(lru_k_example)
    add_test(NAME lru_k_example_smoke COMMAND lru_k_example)
endif()

include(GNUInstallDirs)
install(TARGETS lru_k EXPORT lru_kTargets)
install(DIRECTORY include/lru_k DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT lru_kTargets NAMESPACE lru_k:: DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/lru_k)
