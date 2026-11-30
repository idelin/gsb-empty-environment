cmake_minimum_required(VERSION 3.16)
project(ps_dcf75f2634 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(htb INTERFACE)
target_include_directories(htb INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)

option(HTB_BUILD_TESTS "Build the HTB acceptance tests" ON)
if(HTB_BUILD_TESTS)
    add_executable(htb_tests tests/test_htb.cpp)
    target_link_libraries(htb_tests PRIVATE htb)
    target_compile_options(htb_tests PRIVATE
        -Wall -Wextra -Wconversion -Werror)
    include(CTest)
    add_test(NAME htb_acceptance COMMAND htb_tests)
endif()
