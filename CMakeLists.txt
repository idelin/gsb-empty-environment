cmake_minimum_required(VERSION 3.16)
project(pgsb_exact_delaunay LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(pgsb_exact_delaunay INTERFACE)
target_include_directories(pgsb_exact_delaunay INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>)
target_compile_features(pgsb_exact_delaunay INTERFACE cxx_std_20)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(PGSB_BUILD_TESTS "Build validation and benchmark drivers" ON)

if(PGSB_BUILD_TESTS)
    enable_testing()

    add_executable(pgsb_smoke tests/smoke.cpp)
    target_link_libraries(pgsb_smoke PRIVATE pgsb_exact_delaunay)
    add_test(NAME smoke COMMAND pgsb_smoke)

    add_executable(pgsb_validate tests/validate.cpp)
    target_link_libraries(pgsb_validate PRIVATE pgsb_exact_delaunay)
    add_test(NAME validate COMMAND pgsb_validate)

    add_executable(pgsb_bench tests/bench.cpp)
    target_link_libraries(pgsb_bench PRIVATE pgsb_exact_delaunay)
endif()
