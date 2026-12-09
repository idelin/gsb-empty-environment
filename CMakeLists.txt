cmake_minimum_required(VERSION 3.16)
project(w10b2_764227d75d CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

include(CTest)

add_library(interval_audit INTERFACE)
target_include_directories(interval_audit INTERFACE
    ${CMAKE_CURRENT_SOURCE_DIR}/src)

if(BUILD_TESTING)
    add_executable(interval_tests tests/test_interval_audit.cpp)
    target_link_libraries(interval_tests PRIVATE interval_audit)
    target_compile_options(interval_tests PRIVATE -O2 -Wall -Wextra -Wpedantic)
    add_test(NAME interval_audit_tests COMMAND interval_tests)

    add_executable(interval_bench benchmark/bench_interval_audit.cpp)
    target_link_libraries(interval_bench PRIVATE interval_audit)
    target_compile_options(interval_bench PRIVATE -O3 -Wall -Wextra)
endif()
