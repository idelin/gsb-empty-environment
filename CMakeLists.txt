cmake_minimum_required(VERSION 3.20)
project(w11_49e77619df LANGUAGES CXX)

option(WEIGHTED_KCENTER_BUILD_TESTS "Build unit tests" ON)
option(WEIGHTED_KCENTER_BUILD_BENCHMARK "Build the stress benchmark" ON)

include(GNUInstallDirs)

add_library(weighted_kcenter STATIC src/weighted_kcenter.cpp)
add_library(weighted_kcenter::weighted_kcenter ALIAS weighted_kcenter)

target_compile_features(weighted_kcenter PUBLIC cxx_std_20)
target_include_directories(
    weighted_kcenter
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(weighted_kcenter PRIVATE -Wall -Wextra -Wpedantic)
endif()

if(WEIGHTED_KCENTER_BUILD_TESTS)
    enable_testing()
    add_executable(weighted_kcenter_tests tests/test_weighted_kcenter.cpp)
    target_link_libraries(
        weighted_kcenter_tests PRIVATE weighted_kcenter::weighted_kcenter)
    add_test(NAME weighted_kcenter_tests COMMAND weighted_kcenter_tests)
endif()

if(WEIGHTED_KCENTER_BUILD_BENCHMARK)
    add_executable(weighted_kcenter_benchmark bench/benchmark.cpp)
    target_link_libraries(
        weighted_kcenter_benchmark PRIVATE weighted_kcenter::weighted_kcenter)
endif()

install(
    TARGETS weighted_kcenter
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(
    FILES include/weighted_kcenter.hpp
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
