cmake_minimum_required(VERSION 3.16)
project(w10b2_ee146a3093 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(cpm_interface INTERFACE)
target_include_directories(cpm_interface INTERFACE
    ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_features(cpm_interface INTERFACE cxx_std_17)
add_library(cpm::cpm ALIAS cpm_interface)

add_executable(cpm_tests tests/test_cpm.cpp)
target_link_libraries(cpm_tests PRIVATE cpm_interface)
target_compile_options(cpm_tests PRIVATE
    $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall>
    $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wextra>)

add_executable(cpm_bench bench/cpm_bench.cpp)
target_link_libraries(cpm_bench PRIVATE cpm_interface)
target_compile_options(cpm_bench PRIVATE
    $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-O3>
    $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-DNDEBUG>
    $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall>
    $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wextra>)

enable_testing()
add_test(NAME cpm_tests COMMAND cpm_tests)
