cmake_minimum_required(VERSION 3.16)
project(ps_32f0deb518 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(sccp INTERFACE)
target_include_directories(sccp INTERFACE
    ${CMAKE_CURRENT_SOURCE_DIR}/include)

option(SCCP_BUILD_TESTS "Build SCCP tests and demos" ON)
if(SCCP_BUILD_TESTS)
    enable_testing()

    add_executable(sccp_tests tests/test_sccp.cpp)
    target_link_libraries(sccp_tests PRIVATE sccp)
    target_compile_options(sccp_tests PRIVATE -Wall -Wextra -Wpedantic)
    add_test(NAME sccp_tests COMMAND sccp_tests)

    add_executable(sccp_demo examples/demo.cpp)
    target_link_libraries(sccp_demo PRIVATE sccp)
    target_compile_options(sccp_demo PRIVATE -Wall -Wextra -Wpedantic)
endif()
