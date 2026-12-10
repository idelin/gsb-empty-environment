cmake_minimum_required(VERSION 3.16)
project(w10b3_ad5e8cda19 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(tail_risk INTERFACE)
target_include_directories(tail_risk INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>)
target_compile_features(tail_risk INTERFACE cxx_std_17)

enable_testing()

add_executable(tail_risk_test tests/tail_risk_test.cpp)
target_link_libraries(tail_risk_test PRIVATE tail_risk)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(tail_risk_test PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_test(NAME tail_risk_test COMMAND tail_risk_test)

add_executable(tail_risk_bench bench/bench_tail_risk.cpp)
target_link_libraries(tail_risk_bench PRIVATE tail_risk)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(tail_risk_bench PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_custom_target(tail_risk_bench_run
    COMMAND tail_risk_bench --n=10000000 --cap=65536
    DEPENDS tail_risk_bench
    WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
    COMMENT "Running 10,000,000-sample tail-risk benchmark")

include(GNUInstallDirs)
install(FILES include/tail_risk/tail_risk.hpp
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/tail_risk)
