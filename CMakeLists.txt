cmake_minimum_required(VERSION 3.16)
project(nvmetcp VERSION 1.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(nvmetcp INTERFACE)
add_library(nvmetcp::nvmetcp ALIAS nvmetcp)
target_include_directories(
    nvmetcp
    INTERFACE
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>)

include(CTest)
if(BUILD_TESTING)
    add_executable(nvmetcp_tests tests/test_nvmetcp.cpp)
    target_link_libraries(nvmetcp_tests PRIVATE nvmetcp::nvmetcp)
    target_compile_options(
        nvmetcp_tests
        PRIVATE
            -Wall
            -Wextra
            -Wconversion
            -Werror)
    add_test(NAME nvmetcp_tests COMMAND nvmetcp_tests)
endif()
