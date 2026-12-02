cmake_minimum_required(VERSION 3.16)
project(ps_d2b9f70be5 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(LLDP_BUILD_TESTS "Build LLDP library tests" ON)
option(LLDP_ENABLE_SANITIZERS "Build with ASan + UBSan" OFF)

add_library(lldp
    include/lldp/tlv_codec.cpp
    include/lldp/adjacency_table.cpp)
target_include_directories(lldp PUBLIC include)
target_compile_options(lldp PRIVATE
    -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion)

if(LLDP_ENABLE_SANITIZERS)
    target_compile_options(lldp PUBLIC -fsanitize=address,undefined
        -fno-omit-frame-pointer)
    target_link_options(lldp PUBLIC -fsanitize=address,undefined)
endif()

add_executable(lldp_demo examples/demo.cpp)
target_link_libraries(lldp_demo PRIVATE lldp)

if(LLDP_BUILD_TESTS)
    enable_testing()
    foreach(test_name test_tlv_codec test_adjacency test_fuzz)
        add_executable(${test_name} tests/${test_name}.cpp)
        target_include_directories(${test_name} PRIVATE tests)
        target_link_libraries(${test_name} PRIVATE lldp)
        target_compile_options(${test_name} PRIVATE
            -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion)
        add_test(NAME ${test_name} COMMAND ${test_name})
    endforeach()
endif()
