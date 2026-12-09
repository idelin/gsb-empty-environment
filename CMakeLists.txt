cmake_minimum_required(VERSION 3.16)
project(w09_6c3b776be3 CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(gsb_nurbs_intersection INTERFACE)
target_include_directories(gsb_nurbs_intersection INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>)
target_compile_features(gsb_nurbs_intersection INTERFACE cxx_std_20)

enable_testing()

add_executable(test_gsb tests/test_gsb.cpp)
target_link_libraries(test_gsb PRIVATE gsb_nurbs_intersection)
target_include_directories(test_gsb PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(test_gsb PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_test(NAME gsb_core_suite COMMAND test_gsb)

add_executable(bench_gsb bench/bench_gsb.cpp)
target_link_libraries(bench_gsb PRIVATE gsb_nurbs_intersection)
target_include_directories(bench_gsb PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(bench_gsb PRIVATE -O3 -DNDEBUG)
endif()

add_executable(stress_large tests/stress_large.cpp)
target_link_libraries(stress_large PRIVATE gsb_nurbs_intersection)
target_include_directories(stress_large PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(stress_large PRIVATE -O3 -DNDEBUG)
endif()
