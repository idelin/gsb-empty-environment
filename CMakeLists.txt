cmake_minimum_required(VERSION 3.16)
project(signal_monitor VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(signal_monitor INTERFACE)
add_library(signal_monitor::signal_monitor ALIAS signal_monitor)
target_include_directories(signal_monitor INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>)
target_compile_features(signal_monitor INTERFACE cxx_std_20)

option(SIGNAL_MONITOR_BUILD_TESTS "Build the engine tests" ON)
option(SIGNAL_MONITOR_BUILD_BENCHMARK "Build the benchmark executable" ON)

if(SIGNAL_MONITOR_BUILD_TESTS)
    enable_testing()
    add_executable(signal_monitor_tests tests/test_signal_monitor.cpp)
    target_link_libraries(signal_monitor_tests PRIVATE signal_monitor)
    add_test(NAME signal_monitor_tests COMMAND signal_monitor_tests)
endif()

if(SIGNAL_MONITOR_BUILD_BENCHMARK)
    add_executable(signal_monitor_benchmark bench/benchmark_signal_monitor.cpp)
    target_link_libraries(signal_monitor_benchmark PRIVATE signal_monitor)
endif()

include(GNUInstallDirs)
install(TARGETS signal_monitor EXPORT signal_monitorTargets)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT signal_monitorTargets
    NAMESPACE signal_monitor::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/signal_monitor)
